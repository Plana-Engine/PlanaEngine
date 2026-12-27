//! Finds the games beside the engine and opens the library of one.

use std::path::{Path, PathBuf};
use std::sync::atomic::AtomicBool;
use std::time::Instant;

use plana_core::error::{Error, ErrorCode, Result};
use plana_core::names::describe_unknown_name;
use plana_gameplay::game::Game;
use plana_launch::project::{GameProject, PROJECT_FILE};
use plana_platform::disk::{path_text, real_path};
use plana_platform::process::{executable_folder, run};
use plana_runtime::game_build::{OutsideProfile, has_own_code, outside_build, outside_library};
use plana_runtime::game_library::{GameLibrary, library_file_name};

/// As far as the content folders are looked for.
const SEARCHED_LEVELS: usize = 4;
/// The game that every new one starts from.
pub const TEMPLATE: &str = "template_3d";

pub struct OpenGame {
    pub library: GameLibrary,
    pub game: Box<dyn Game>,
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

/// The game that `--game` names.
#[derive(Clone, Debug)]
pub struct GameFolder {
    pub path: PathBuf,
    pub project: GameProject,
    /// In a folder of its own instead of the engine's `games/`.
    pub is_outside: bool,
}

/// `game` is the name of a folder in `games/`, or the path of one anywhere.
pub fn find_game(game: &str) -> Result<GameFolder> {
    let path = Path::new(game);
    let is_name = path.components().count() == 1 && path.file_name().is_some();
    let games = find_games_folder().unwrap_or_default();
    if !is_name {
        let path = real_path(&std::path::absolute(path).unwrap_or(path.to_owned()));
        return Ok(GameFolder {
            project: GameProject::read(&path)?,
            is_outside: path.parent() != Some(&real_path(&games)),
            path,
        });
    }
    let known = list_games(&games);
    if !known.iter().any(|known| known == game) {
        let problem = describe_unknown_name("game", game, &known);
        let problem =
            format!("{problem}; one outside games/ is opened by its path, as in ./{game}");
        return Err(Error::new(ErrorCode::NotFound, problem));
    }
    let path = games.join(game);
    Ok(GameFolder {
        project: GameProject::read(&path)?,
        path,
        is_outside: false,
    })
}

impl GameFolder {
    /// It is built apart from the engine.
    pub fn has_outside_code(&self) -> bool {
        self.is_outside && has_own_code(&self.path)
    }

    /// The library of a game that nobody builds here: one of the engine's, or the template's, which plays every game
    /// without code of its own.
    pub fn library_of_engine(&self) -> PathBuf {
        let name = if self.is_outside {
            TEMPLATE
        } else {
            &self.project.name
        };
        executable_folder().join(library_file_name(name))
    }

    /// Builds first what changed in a game outside. `takes_old_code`: when that fails, the last code that was built
    /// runs, so that the person can correct the new one in the Editor.
    pub fn open(&self, takes_old_code: bool) -> Result<OpenGame> {
        let library = if self.has_outside_code() {
            let profile = OutsideProfile::Making;
            let library = outside_library(&self.path, &self.project.name, profile);
            if let Err(error) = build_outside_game(&self.path, profile) {
                if !takes_old_code || !library.is_file() {
                    return Err(error);
                }
                log::error!("{}; the code that was built before runs", error.message);
            }
            library
        } else {
            self.library_of_engine()
        };
        if !self.is_outside {
            check_built_with_engine(&self.project.name, &library)?;
        }
        let (library, game) = GameLibrary::open(&library)?;
        Ok(OpenGame { library, game })
    }
}

/// The error is what the compiler says is wrong.
pub fn build_outside_game(game: &Path, profile: OutsideProfile) -> Result<()> {
    let start = Instant::now();
    let build = run(
        outside_build(game, profile)?,
        &AtomicBool::new(false),
        || (),
    )?;
    if build.exit_code != 0 {
        let mut lines = build.error_lines;
        let first = lines.iter().position(|line| line.starts_with("error"));
        let errors = lines.split_off(first.unwrap_or(0)).join("\n");
        let message = format!("the code of the game was not built:\n{errors}");
        return Err(Error::new(ErrorCode::InvalidData, message));
    }
    log::info!("Built the game in {:.1} s", start.elapsed().as_secs_f64());
    Ok(())
}

fn is_older(file: &Path, other: &Path) -> bool {
    let time = |file| std::fs::metadata(file).and_then(|metadata| metadata.modified());
    matches!((time(file), time(other)), (Ok(file), Ok(other)) if file < other)
}

fn check_built_with_engine(name: &str, library: &Path) -> Result<()> {
    if !library.is_file() {
        let message = format!(
            "the game '{name}' is not built ('{}' is missing); run cargo build",
            path_text(library)
        );
        return Err(Error::new(ErrorCode::NotFound, message));
    }
    let engine = executable_folder().join(library_file_name("plana_dylib"));
    if is_older(library, &engine) {
        // Its calls lead to where the functions of the older engine were.
        let message = format!("the game '{name}' is built for an older engine; run cargo build");
        return Err(Error::new(ErrorCode::Refused, message));
    }
    Ok(())
}
