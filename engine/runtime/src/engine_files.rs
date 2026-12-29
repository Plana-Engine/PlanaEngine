//! The files that the running program was started from.

use std::path::{Path, PathBuf};
use std::time::{Duration, SystemTime};

use log::warn;
use plana_core::error::{Error, ErrorCode, Result};
use plana_platform::disk::path_text;
use plana_platform::process::wait_for_process_exit;

pub(crate) const ENGINE_DYLIB: &str = "plana_dylib";
const ASIDE_PREFIX: &str = ".running_";

pub(crate) fn built_time(file: &Path) -> Option<SystemTime> {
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

    /// Windows lets nobody write a file that runs. So it goes on under another name, and a copy takes its place for
    /// the next build to replace. The copy is what an earlier run left behind, if there is one: Windows looks through a
    /// new file for a third of a second when it starts.
    pub fn make_room(&self) {
        for (file, _) in &self.built {
            for name in names_of(file) {
                if let Err(error) = step_aside(&name) {
                    warn!("{}; a new engine cannot be built now", error.message);
                }
            }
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

/// The names under which this file went on in programs that have ended.
fn leftovers_of(file: &Path) -> Vec<PathBuf> {
    let entries = file.parent().map(std::fs::read_dir);
    let entries = entries.into_iter().flatten().flatten().flatten();
    let is_leftover = |path: &PathBuf| {
        let name = path.file_name().unwrap_or_default().to_string_lossy();
        let of_process = name.strip_prefix(ASIDE_PREFIX);
        let Some((process, of_file)) = of_process.and_then(|rest| rest.split_once('_')) else {
            return false;
        };
        let has_ended = |process| wait_for_process_exit(process, Duration::ZERO);
        file.ends_with(of_file) && process.parse().is_ok_and(has_ended)
    };
    entries
        .map(|entry| entry.path())
        .filter(is_leftover)
        .collect()
}

fn step_aside(file: &Path) -> Result<()> {
    let name = file.file_name().unwrap_or_default().to_string_lossy();
    let aside = file.with_file_name(format!("{ASIDE_PREFIX}{}_{name}", std::process::id()));
    if aside.exists() {
        return Ok(());
    }
    let replace_by_copy = || {
        let built = std::fs::metadata(file)?;
        let time = built.modified()?;
        let is_same = |leftover: &PathBuf| {
            let found = std::fs::metadata(leftover);
            found.is_ok_and(|found| {
                found.len() == built.len() && found.modified().ok() == Some(time)
            })
        };
        let leftovers = leftovers_of(file);
        let copy = leftovers.iter().find(|leftover| is_same(leftover));
        std::fs::rename(file, &aside)?;
        if let Some(copy) = copy {
            std::fs::rename(copy, file)?;
        } else {
            std::fs::copy(&aside, file)?;
            // Cargo builds again what is newer than what was made from it.
            let copy = std::fs::File::options().write(true).open(file)?;
            copy.set_modified(time)?;
        }
        for leftover in leftovers {
            let _ = std::fs::remove_file(leftover);
        }
        Ok(())
    };
    replace_by_copy().map_err(|error: std::io::Error| {
        let message = format!("'{}' cannot step aside: {error}", path_text(file));
        Error::new(ErrorCode::IoFailed, message)
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    const ENDED_PROCESS: u32 = u32::MAX - 1;

    #[test]
    fn a_running_file_steps_aside_for_a_copy_and_what_ended_programs_left_is_used_again() {
        let folder = tempfile::tempdir().unwrap();
        let in_folder = |name: String| folder.path().join(name);
        let file = in_folder("engine".to_owned());
        let aside = in_folder(format!("{ASIDE_PREFIX}{}_engine", std::process::id()));
        let left = in_folder(format!("{ASIDE_PREFIX}{ENDED_PROCESS}_engine"));
        let text = |file: &Path| std::fs::read_to_string(file).unwrap();
        std::fs::write(&file, "engine").unwrap();
        let time = built_time(&file).unwrap();
        let start = || {
            let built = EngineFiles::of([file.clone()]);
            built.make_room();
            assert!(!built.have_changed());
        };
        start();
        assert_eq!(
            (text(&file), text(&aside)),
            ("engine".into(), "engine".into())
        );

        std::fs::rename(&aside, &left).unwrap();
        std::fs::write(&left, "ENGINE").unwrap();
        let of_ended = std::fs::File::options().write(true).open(&left).unwrap();
        of_ended.set_modified(time).unwrap();
        start();
        assert_eq!(
            (text(&file), text(&aside)),
            ("ENGINE".into(), "engine".into())
        );
        assert!(!left.exists());

        // A build has written another engine since.
        std::fs::rename(&aside, &left).unwrap();
        std::fs::write(&file, "new engine").unwrap();
        start();
        assert_eq!(
            (text(&file), text(&aside)),
            ("new engine".into(), "new engine".into())
        );
        assert!(!left.exists());
    }
}
