//! Loads the shared library of a game, and lets its next build take over the running world.

use std::env::consts::{DLL_PREFIX, DLL_SUFFIX};
use std::error::Error as _;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicU32, Ordering};
use std::time::Duration;

use memchr::memmem;
use plana_core::error::{Error, ErrorCode, Result, ResultContext as _};
use plana_dylib::{BUILD_MARK, CREATE_GAME, CreateGame, ENGINE_BUILD, Game};
use plana_platform::disk::{path_text, read_file};
use plana_platform::process::wait_for_process_exit;

use crate::engine_files::{ENGINE_DYLIB, EngineFiles};
use crate::runtime::Runtime;

static NEXT_COPY: AtomicU32 = AtomicU32::new(0);
const COPIES_FOLDER: &str = "game_libraries";

/// The file that cargo makes of a library crate.
pub fn library_file_name(crate_name: &str) -> String {
    format!("{DLL_PREFIX}{crate_name}{DLL_SUFFIX}")
}

/// The file that a game is built into. What runs is a copy, so that the next build can write it.
pub struct GameLibrary {
    built: PathBuf,
    copies: PathBuf,
    engine: EngineFiles,
}

impl GameLibrary {
    /// Loads the game in this file. The engine library that runs lies beside it.
    pub fn open(built: &Path) -> Result<(Self, Box<dyn Game>)> {
        let folder = built.parent().unwrap_or(Path::new(""));
        let copies = folder.join(COPIES_FOLDER);
        remove_leftover_copies(&copies);
        let library = Self {
            built: built.to_owned(),
            copies,
            engine: EngineFiles::of([folder.join(library_file_name(ENGINE_DYLIB))]),
        };
        let game = library.load_built()?;
        Ok((library, game))
    }

    /// The running game goes on with the code that was built last. Returns what that code could not take over; with an
    /// error the old code goes on.
    pub fn reload(&self, runtime: &mut Runtime) -> Result<Vec<String>> {
        let game = self.load_built()?;
        runtime.swap_game(Some(game))
    }

    fn load_built(&self) -> Result<Box<dyn Game>> {
        let number = NEXT_COPY.fetch_add(1, Ordering::Relaxed);
        let folder = format!("{}_{number}", std::process::id());
        let copy = copy_library(&self.built, &self.copies.join(folder))?;
        // The system finds no difference in layout when it loads a library. Asked after the copy, as a build may run.
        if self.engine.have_changed() {
            return Err(Error::new(
                ErrorCode::Refused,
                "the engine was built again too, so the program has to restart to run the new game code",
            ));
        }
        check_engine_build(&copy)?;
        // An installed engine has the name of its build instead, as its files keep no order when they are unpacked.
        if ENGINE_BUILD.is_empty() && self.engine.is_older(&self.built) {
            let game = path_text(&self.built);
            let message = format!("'{game}' is built for an older engine; run cargo build");
            return Err(Error::new(ErrorCode::Refused, message));
        }
        create_game(&copy).context("game library")
    }
}

/// The game of a player's package, which nobody builds again.
pub fn open_shipped_game(library: &Path) -> Result<Box<dyn Game>> {
    check_engine_build(library)?;
    create_game(library).context("game library")
}

/// The system would load a game of another engine, whose types may lie differently in memory.
fn check_engine_build(library: &Path) -> Result<()> {
    if ENGINE_BUILD.is_empty() {
        return Ok(());
    }
    let bytes = read_file(library)?;
    let mark = BUILD_MARK.as_bytes();
    let found = memmem::find(&bytes, mark);
    let built_for = found.map(|place| {
        let rest = &bytes[place + mark.len()..];
        let end = rest.iter().position(|&byte| byte == 0).unwrap_or(0);
        String::from_utf8_lossy(&rest[..end]).into_owned()
    });
    if built_for.as_deref() == Some(ENGINE_BUILD) {
        return Ok(());
    }
    let built_for = built_for.unwrap_or_else(|| "an unknown one".to_owned());
    let message = format!(
        "the game was built for engine {built_for} and this is {ENGINE_BUILD}; build it again"
    );
    Err(Error::new(ErrorCode::Refused, message))
}

/// Each copy lies in a folder named `<process>_<number>`, and stays while its process runs.
fn remove_leftover_copies(copies: &Path) {
    let Ok(folders) = std::fs::read_dir(copies) else {
        return;
    };
    for folder in folders.flatten() {
        let name = folder.file_name();
        let process = name.to_string_lossy();
        let process = process.split('_').next().and_then(|id| id.parse().ok());
        if process.is_some_and(|process| wait_for_process_exit(process, Duration::ZERO)) {
            // Another program may do the same just now.
            let _ = std::fs::remove_dir_all(folder.path());
        }
    }
}

fn copy_library(built: &Path, folder: &Path) -> Result<PathBuf> {
    let copy = folder.join(built.file_name().unwrap_or_default());
    std::fs::create_dir_all(folder)
        .and_then(|()| std::fs::copy(built, &copy))
        .map_err(|error| {
            let (built, folder) = (path_text(built), path_text(folder));
            let message =
                format!("game library '{built}' cannot be copied to '{folder}' ({error})");
            Error::new(ErrorCode::IoFailed, message)
        })?;
    // For the callstacks of a crash.
    let symbols = built.with_extension("pdb");
    if symbols.is_file() {
        let _ = std::fs::copy(&symbols, copy.with_extension("pdb"));
    }
    Ok(copy)
}

/// The library stays loaded until the program ends: names, type descriptions and log lines of its game are `'static`.
#[allow(unsafe_code)]
fn create_game(file: &Path) -> Result<Box<dyn Game>> {
    // SAFETY: A library made with `game_library!` runs nothing when it loads and has this function with this type.
    // `load_built` has made sure that it was built for the engine that runs.
    unsafe {
        let library = libloading::Library::new(file).map_err(|error| {
            let reason = error
                .source()
                .map_or(error.to_string(), ToString::to_string);
            let message = format!("'{}' did not load: {reason}", path_text(file));
            Error::new(ErrorCode::IoFailed, message)
        })?;
        let library = Box::leak(Box::new(library));
        let create = library.get::<CreateGame>(CREATE_GAME.as_bytes());
        let create = create.map_err(|error| {
            let message = format!(
                "'{}' is no game library: it has no {CREATE_GAME} ({error})",
                path_text(file)
            );
            Error::invalid(message)
        })?;
        Ok(create())
    }
}
