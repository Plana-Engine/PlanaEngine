//! Finds the games beside the engine and opens the library of one.

use std::path::{Path, PathBuf};
use std::time::{Duration, Instant};

use plana_core::error::{Error, ErrorCode, Result};
use plana_core::names::describe_unknown_name;
use plana_gameplay::game::Game;
use plana_launch::project::GameProject;
use plana_platform::disk::{path_text, real_path};
use plana_platform::known_games::{is_game, rename_old_project_file};
use plana_platform::process::executable_folder;
use plana_runtime::game_build::{
    self, BuildOutcome, FinishedBuild, GameBuild, OutsideBuild, has_own_code, outside_library,
};
use plana_runtime::game_library::{GameLibrary, library_file_name};

use crate::old_content::{convert_local_content, convert_old_game};

/// The game that every new one starts from.
pub const TEMPLATE: &str = "template_3d";

pub struct OpenGame {
    pub library: GameLibrary,
    pub game: Box<dyn Game>,
}

pub fn find_samples_folder() -> Option<PathBuf> {
    game_build::find_samples_folder(&executable_folder())
}

/// The folder of every game, by name.
fn list_games(games: &Path) -> Vec<String> {
    let folders = std::fs::read_dir(games).into_iter().flatten().flatten();
    let mut names: Vec<_> = folders
        .filter(|folder| is_game(&folder.path()))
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
    /// In a folder of its own instead of the engine's `samples/`.
    pub is_outside: bool,
}

/// `game` is the name of a folder in `samples/`, or the path of one anywhere.
pub fn find_game(game: &str) -> Result<GameFolder> {
    let path = Path::new(game);
    let is_name = path.components().count() == 1 && path.file_name().is_some();
    let games = find_samples_folder().unwrap_or_default();
    if !is_name {
        let path = real_path(&std::path::absolute(path).unwrap_or(path.to_owned()));
        rename_old_project_file(&path)?;
        let is_outside = path.parent() != Some(&real_path(&games));
        if is_outside {
            convert_old_game(&path)?;
        } else {
            convert_local_content(&path.join("content/local"));
        }
        return Ok(GameFolder {
            project: GameProject::read(&path)?,
            is_outside,
            path,
        });
    }
    let known = list_games(&games);
    if !known.iter().any(|known| known == game) {
        let problem = describe_unknown_name("game", game, &known);
        let problem =
            format!("{problem}; one outside samples/ is opened by its path, as in ./{game}");
        return Err(Error::not_found(problem));
    }
    let path = games.join(game);
    convert_local_content(&path.join("content/local"));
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
    /// without code of its own. `programs`: the folder of the engine's programs.
    pub fn library_of_engine(&self, programs: &Path) -> PathBuf {
        let name = if self.is_outside {
            TEMPLATE
        } else {
            &self.project.name
        };
        programs.join(library_file_name(name))
    }

    /// Builds first what changed in a game outside. `takes_old_code`: when that fails, the last code that was built
    /// runs, so that the person can correct the new one in the Editor.
    pub fn open(&self, takes_old_code: bool) -> Result<OpenGame> {
        let library = if self.has_outside_code() {
            let build = OutsideBuild::Making;
            let library = outside_library(&self.path, &self.project.name, build);
            if let Err(error) = build_outside_game(&self.path, build) {
                // A refusal is about the engine: no code of the game runs with this one.
                let is_refused = error.code == ErrorCode::Refused;
                if is_refused || !takes_old_code || !library.is_file() {
                    return Err(error);
                }
                log::error!("{}; the code that was built before runs", error.message);
            }
            library
        } else {
            self.library_of_engine(&executable_folder())
        };
        self.open_library(&library)
    }

    /// As it was just built for a package.
    pub fn open_shipped(&self) -> Result<OpenGame> {
        if self.has_outside_code() {
            let build = OutsideBuild::Shipping;
            self.open_library(&outside_library(&self.path, &self.project.name, build))
        } else {
            self.open_library(&self.library_of_engine(&executable_folder()))
        }
    }

    fn open_library(&self, library: &Path) -> Result<OpenGame> {
        if !self.is_outside {
            check_is_built(&self.project.name, library)?;
        }
        let (library, game) = GameLibrary::open(library)?;
        Ok(OpenGame { library, game })
    }
}

/// The error is what the compiler says is wrong.
pub fn build_outside_game(game: &Path, build: OutsideBuild) -> Result<()> {
    let finished = finish_outside(game, build)?;
    match finished.outcome {
        BuildOutcome::Failed => {
            let errors = finished.errors().trim_end();
            let message = format!("the code of the game was not built:\n{errors}");
            return Err(Error::invalid(message));
        }
        // A package takes the engine that was built for it.
        BuildOutcome::EngineChanged if build != OutsideBuild::Shipping => {
            let message = "the sources of the engine had changed, so it was built again; start the program again";
            return Err(Error::refused(message));
        }
        BuildOutcome::EngineChanged | BuildOutcome::GameOnly => {}
    }
    log::info!("Built the game in {:.1} s", finished.build_sec);
    Ok(())
}

/// Whether the tests of the game's code passed. Prints what they say.
pub fn test_game(game: &GameFolder) -> Result<bool> {
    if !game.is_outside {
        let message = "the tests of the engine's samples run with cargo test --workspace";
        return Err(Error::refused(message));
    }
    if !has_own_code(&game.path) {
        let message = format!(
            "the game '{}' has no code to test; --add-code gives it some",
            game.project.name
        );
        return Err(Error::refused(message));
    }
    let finished = finish_outside(&game.path, OutsideBuild::Testing)?;
    print!("{}", finished.output);
    Ok(finished.outcome != BuildOutcome::Failed)
}

fn finish_outside(game: &Path, build: OutsideBuild) -> Result<FinishedBuild> {
    let program = std::env::current_exe().unwrap_or_default();
    let mut cargo = GameBuild::new(&program);
    cargo.start_outside(game, build)?;
    let mut tells_at = Some(Instant::now() + Duration::from_secs(3));
    loop {
        if let Some(finished) = cargo.take_result() {
            return Ok(finished);
        }
        if tells_at.is_some_and(|time| Instant::now() > time) {
            log::info!("Building the code");
            tells_at = None;
        }
        std::thread::sleep(Duration::from_millis(5));
    }
}

fn check_is_built(name: &str, library: &Path) -> Result<()> {
    if !library.is_file() {
        let message = format!(
            "the game '{name}' is not built ('{}' is missing); run cargo build",
            path_text(library)
        );
        return Err(Error::not_found(message));
    }
    Ok(())
}
