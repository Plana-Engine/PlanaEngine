//! The program of a package that `plana --package` makes: it plays the game library beside it.
#![windows_subsystem = "windows"]

use std::process::ExitCode;

use plana_core::error::Result;
use plana_gameplay::game::Game;
use plana_launch::player::run_game;
use plana_launch::project::{GameProject, PROJECT_FILE};
use plana_platform::disk::read_file;
use plana_platform::pak::PACKAGE_DATA_FOLDER_NAME;
use plana_platform::platform::show_error;
use plana_platform::process::executable_folder;
use plana_runtime::game_library::{library_file_name, open_shipped_game};

fn main() -> ExitCode {
    match open_game() {
        Ok((game, project)) => run_game(game, &project),
        Err(error) => {
            show_error(&error.message);
            ExitCode::FAILURE
        }
    }
}

fn open_game() -> Result<(Box<dyn Game>, String)> {
    let folder = executable_folder();
    let file = folder.join(PACKAGE_DATA_FOLDER_NAME).join(PROJECT_FILE);
    let text = String::from_utf8_lossy(&read_file(&file)?).into_owned();
    let name = GameProject::parse(&text)?.name;
    Ok((
        open_shipped_game(&folder.join(library_file_name(&name)))?,
        text,
    ))
}
