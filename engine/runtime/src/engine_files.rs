//! The files that the running program was started from.

use std::fs::File;
use std::path::{Path, PathBuf};
use std::time::{Duration, SystemTime};

use log::warn;
use plana_core::error::{Error, ErrorCode, Result};
use plana_platform::disk::path_text;
use plana_platform::process::wait_for_process_exit;

pub(crate) const ENGINE_DYLIB: &str = "plana_dylib";
const ASIDE_PREFIX: &str = ".running_";

fn built_time(file: &Path) -> Option<SystemTime> {
    std::fs::metadata(file).ok()?.modified().ok()
}

/// Files that run, as they were when the program started.
pub(crate) struct EngineFiles {
    /// `None` for one that is not there, as the library of a program that has the engine in itself.
    built: Vec<(PathBuf, Option<SystemTime>)>,
}

impl EngineFiles {
    pub fn of(files: impl IntoIterator<Item = PathBuf>) -> Self {
        let timed = |file: PathBuf| {
            let time = built_time(&file);
            (file, time)
        };
        Self {
            built: files.into_iter().map(timed).collect(),
        }
    }

    /// Whether a build has written one of them since.
    pub fn have_changed(&self) -> bool {
        self.built
            .iter()
            .any(|(file, time)| built_time(file) != *time)
    }

    /// Whether this was built before one of them. Cargo links a game after the engine that it is for.
    pub fn is_older(&self, file: &Path) -> bool {
        let time = built_time(file);
        self.built.iter().any(|(_, built)| time < *built)
    }
}

/// Windows lets nobody write a file that runs. So it goes on under another name, and a copy takes its place for the next
/// build to replace.
pub(crate) fn make_room(running: &[PathBuf]) {
    for name in running.iter().flat_map(|file| names_of(file)) {
        remove_leftovers(&name);
        if let Err(error) = step_aside(&name) {
            warn!("{}; a new engine cannot be built now", error.message);
        }
    }
}

/// Cargo keeps what it links in `build/<package>/<hash>/out` and makes a second name for it beside the program.
fn names_of(file: &Path) -> Vec<PathBuf> {
    let (Some(folder), Some(name)) = (file.parent(), file.file_name()) else {
        return Vec::new();
    };
    let folders_in = |folder: PathBuf| {
        let entries = std::fs::read_dir(folder).into_iter().flatten().flatten();
        entries.map(|entry| entry.path())
    };
    let hashes = folders_in(folder.join("build")).flat_map(folders_in);
    let linked = hashes.map(|hash| hash.join("out").join(name));
    let names = linked.chain([file.to_owned()]);
    names.filter(|name| name.is_file()).collect()
}

/// What programs that have ended left behind.
fn remove_leftovers(running: &Path) {
    let Some(folder) = running.parent() else {
        return;
    };
    let Ok(files) = std::fs::read_dir(folder) else {
        return;
    };
    for file in files.flatten() {
        let name = file.file_name();
        let name = name.to_string_lossy();
        let process = name.strip_prefix(ASIDE_PREFIX);
        let process = process.and_then(|rest| rest.split('_').next()?.parse().ok());
        if process.is_some_and(|process| wait_for_process_exit(process, Duration::ZERO)) {
            let _ = std::fs::remove_file(file.path());
        }
    }
}

fn step_aside(file: &Path) -> Result<()> {
    let name = file.file_name().unwrap_or_default().to_string_lossy();
    let process = std::process::id();
    let aside = file.with_file_name(format!("{ASIDE_PREFIX}{process}_{name}"));
    if aside.exists() {
        return Ok(());
    }
    let copy = file.with_file_name(format!("{ASIDE_PREFIX}{process}_copy_of_{name}"));
    let replace_by_copy = || {
        std::fs::copy(file, &copy)?;
        // Windows looks through a new file when it is first read. Done here, the next start need not wait for it.
        std::io::copy(&mut File::open(&copy)?, &mut std::io::sink())?;
        // Cargo builds again what is newer than what was made from it.
        let time = std::fs::metadata(file)?.modified()?;
        File::options()
            .write(true)
            .open(&copy)?
            .set_modified(time)?;
        std::fs::rename(file, &aside)?;
        std::fs::rename(&copy, file)
    };
    replace_by_copy().map_err(|error: std::io::Error| {
        let message = format!("'{}' cannot step aside: {error}", path_text(file));
        Error::new(ErrorCode::IoFailed, message)
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_running_file_steps_aside_for_a_copy_of_the_same_time() {
        let folder = tempfile::tempdir().unwrap();
        let file = folder.path().join("engine");
        std::fs::write(&file, "engine").unwrap();
        let built = EngineFiles::of([file.clone()]);
        make_room(std::slice::from_ref(&file));
        assert!(!built.have_changed());

        std::fs::write(&file, "new engine").unwrap();
        let entries = std::fs::read_dir(folder.path()).unwrap();
        let mut texts: Vec<_> = entries
            .map(|entry| std::fs::read_to_string(entry.unwrap().path()).unwrap())
            .collect();
        texts.sort();
        assert_eq!(texts, ["engine", "new engine"]);
    }
}
