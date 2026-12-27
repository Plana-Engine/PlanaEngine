//! Builds the game while the engine runs, and tells whether the engine was built again with it.

use std::env::consts::{DLL_PREFIX, DLL_SUFFIX, EXE_SUFFIX};
use std::path::{Path, PathBuf};
use std::process::Command;
use std::time::SystemTime;

use plana_core::error::{Error, ErrorCode, Result};

pub fn game_library_name() -> String {
    format!("{DLL_PREFIX}trial_game{DLL_SUFFIX}")
}

fn failed(what: &str, file: &Path, error: &std::io::Error) -> Error {
    Error::new(
        ErrorCode::IoFailed,
        format!("{what} {}: {error}", file.display()),
    )
}

/// The files that this program runs from. Windows lets nobody write them, so they step aside under another name, and
/// copies take their places for the next build to replace.
pub struct EngineFiles {
    library: PathBuf,
    built: SystemTime,
    aside: Vec<PathBuf>,
}

impl EngineFiles {
    pub fn make_room(folder: &Path) -> Result<Self> {
        let library = format!("{DLL_PREFIX}trial_engine{DLL_SUFFIX}");
        let mut aside = Vec::new();
        if cfg!(windows) {
            let program = format!("trial_host{EXE_SUFFIX}");
            // Cargo keeps each file under two names; both are the running file.
            for file in [
                folder.join(&library),
                folder.join("deps").join(&library),
                folder.join(&program),
                folder.join("deps").join(&program),
            ] {
                if file.exists() {
                    aside.push(step_aside(&file)?);
                }
            }
        }
        let library = folder.join(library);
        let built = modified(&library)?;
        Ok(Self {
            library,
            built,
            aside,
        })
    }

    pub fn clean_up(&self) {
        for file in &self.aside {
            // The files that still run go with the next start.
            let _ = std::fs::remove_file(file);
        }
    }
}

fn modified(file: &Path) -> Result<SystemTime> {
    std::fs::metadata(file)
        .and_then(|data| data.modified())
        .map_err(|error| failed("time of", file, &error))
}

fn step_aside(file: &Path) -> Result<PathBuf> {
    let name = file
        .file_name()
        .unwrap_or_default()
        .to_string_lossy()
        .into_owned();
    let aside = file.with_file_name(format!(".running_{}_{name}", std::process::id()));
    let built = modified(file)?;
    std::fs::rename(file, &aside).map_err(|error| failed("rename", file, &error))?;
    std::fs::copy(&aside, file).map_err(|error| failed("copy back", file, &error))?;
    // Cargo builds again what is newer than what was made from it.
    let copy = std::fs::File::options()
        .write(true)
        .open(file)
        .map_err(|error| failed("open", file, &error))?;
    copy.set_modified(built)
        .map_err(|error| failed("set time of", file, &error))?;
    Ok(aside)
}

#[derive(Debug, PartialEq, Eq)]
pub enum Built {
    GameOnly,
    EngineChanged,
}

pub fn build_game(engine: &EngineFiles) -> Result<Built> {
    let mut cargo = Command::new("cargo");
    // Both at once, so that both get the same features of every crate.
    cargo
        .current_dir(Path::new(env!("CARGO_MANIFEST_DIR")).join(".."))
        .args(["build", "--offline", "-p", "trial_host", "-p", "trial_game"]);
    for feature in ["game_side", "everything"] {
        if (feature == "game_side" && cfg!(feature = "game_side"))
            || (feature == "everything" && cfg!(feature = "everything"))
        {
            cargo.args(["--features", &format!("trial_host/{feature}")]);
        }
    }
    // Set by the `cargo run` that started this program; they are not for this build.
    for (name, _) in std::env::vars()
        .filter(|(name, _)| name.starts_with("CARGO_PKG") || name == "CARGO_MANIFEST_DIR")
    {
        cargo.env_remove(name);
    }
    let output = cargo
        .output()
        .map_err(|error| failed("start", Path::new("cargo"), &error))?;
    if !output.status.success() {
        return Err(Error::invalid(
            String::from_utf8_lossy(&output.stderr).into_owned(),
        ));
    }
    let unchanged = modified(&engine.library)? == engine.built;
    Ok(if unchanged {
        Built::GameOnly
    } else {
        Built::EngineChanged
    })
}
