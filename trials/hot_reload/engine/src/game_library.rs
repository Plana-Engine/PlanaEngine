//! Loads a built game library.

use std::path::Path;

use plana_core::error::{Error, ErrorCode, Result};

use crate::GameModule;

type CreateGameModule = extern "Rust" fn() -> Box<dyn GameModule>;

/// Loads a copy, so that the next build can write the file. The library stays loaded until the program ends: type
/// descriptions, names and log lines point into it, and Rust promises that a `'static` never goes away.
pub fn load_copy(built: &Path, copy: &Path) -> Result<Box<dyn GameModule>> {
    let failed = |what: &str, error: String| {
        Error::new(
            ErrorCode::IoFailed,
            format!("{what} {}: {error}", built.display()),
        )
    };
    if let Some(folder) = copy.parent() {
        std::fs::create_dir_all(folder).map_err(|error| failed("folder for", error.to_string()))?;
    }
    std::fs::copy(built, copy).map_err(|error| failed("copy of", error.to_string()))?;
    // SAFETY: Loading runs no code of ours, and `game_module!` is the only thing that makes this symbol, with this
    // type. The caller has made sure that the library was built against the engine that runs (`EngineFile`).
    unsafe {
        let library = Box::leak(Box::new(
            open(copy).map_err(|error| failed("load", error.to_string()))?,
        ));
        let create = library
            .get::<CreateGameModule>(b"plana_create_game_module")
            .map_err(|error| failed("look into", error.to_string()))?;
        Ok(create())
    }
}

unsafe fn open(file: &Path) -> std::result::Result<libloading::Library, libloading::Error> {
    unsafe { libloading::Library::new(file) }
}
