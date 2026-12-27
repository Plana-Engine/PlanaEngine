//! Finds the games beside the engine and opens the library of one.

use std::path::{Path, PathBuf};

use plana_core::error::{Error, ErrorCode, Result};
use plana_core::names::describe_unknown_name;
use plana_gameplay::game::Game;
use plana_launch::project::{GameProject, PROJECT_FILE};
use plana_platform::disk::path_text;
use plana_platform::process::executable_folder;
use plana_runtime::game_library::{GameLibrary, library_file_name};

/// As far as the content folders are looked for.
const SEARCHED_LEVELS: usize = 4;

pub struct OpenGame {
    pub library: GameLibrary,
    pub game: Box<dyn Game>,
    pub project: GameProject,
}

pub fn find_games_folder() -> Option<PathBuf> {
    let programs = executable_folder();
    let mut folders = programs.ancestors().take(SEARCHED_LEVELS);
    folders.find_map(|folder| Some(folder.join("games")).filter(|games| games.is_dir()))
}

/// The folder of every game, by name.
fn list_games(games: &Path) -> Vec<String> {
    let folders = std::fs::read_dir(games).into_iter().flatten().flatten();
    let mut names: Vec<_> = folders
        .filter(|folder| folder.path().join(PROJECT_FILE).is_file())
        .map(|folder| folder.file_name().to_string_lossy().into_owned())
        .collect();
    names.sort();
    names
}

fn read_project(name: &str) -> Result<GameProject> {
    let games = find_games_folder().unwrap_or_default();
    let known = list_games(&games);
    if !known.iter().any(|known| known == name) {
        let problem = describe_unknown_name("game", name, &known);
        return Err(Error::new(ErrorCode::NotFound, problem));
    }
    GameProject::read(&games.join(name))
}

fn is_older(file: &Path, other: &Path) -> bool {
    let time = |file| std::fs::metadata(file).and_then(|metadata| metadata.modified());
    matches!((time(file), time(other)), (Ok(file), Ok(other)) if file < other)
}

/// A game that lies anywhere.
pub fn open_outside_game(folder: &Path, builds: bool) -> Result<OpenGame> {
    let project = GameProject::read(folder)?;
    // Without code of its own it is played by the engine's template.
    if !folder.join("Cargo.toml").is_file() {
        let library = executable_folder().join(library_file_name("template_3d"));
        let (library, game) = GameLibrary::open(&library)?;
        return Ok(OpenGame {
            library,
            game,
            project,
        });
    }
    if builds {
        let start = std::time::Instant::now();
        let status = plana_runtime::game_build::outside_build(folder, "dev")?.status();
        if !status.is_ok_and(|status| status.success()) {
            return Err(Error::new(ErrorCode::Refused, "the game was not built"));
        }
        log::info!("Built the game in {:.1} s", start.elapsed().as_secs_f64());
    }
    let library = folder
        .join("target/debug")
        .join(library_file_name(&project.name));
    let (library, game) = GameLibrary::open(&library)?;
    Ok(OpenGame {
        library,
        game,
        project,
    })
}

pub fn open_game(name: &str) -> Result<OpenGame> {
    let project = read_project(name)?;
    let library = executable_folder().join(library_file_name(name));
    if !library.is_file() {
        let message = format!(
            "the game '{name}' is not built ('{}' is missing); run cargo build",
            path_text(&library)
        );
        return Err(Error::new(ErrorCode::NotFound, message));
    }
    let engine = executable_folder().join(library_file_name("plana_engine_library"));
    if is_older(&library, &engine) {
        // Its calls lead to where the functions of the older engine were.
        let message = format!("the game '{name}' is built for an older engine; run cargo build");
        return Err(Error::new(ErrorCode::Refused, message));
    }
    let (library, game) = GameLibrary::open(&library)?;
    Ok(OpenGame {
        library,
        game,
        project,
    })
}
