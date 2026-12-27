#![windows_subsystem = "windows"]

use std::process::ExitCode;

use plana_core::error::Result;
use plana_launch::player::run_game;
use plana_launch::project::{GameProject, PROJECT_FILE};
use plana_platform::pak::PACKAGE_DATA_FOLDER_NAME;
use plana_platform::platform::show_error;
use plana_platform::process::executable_folder;
use plana_runtime::game_library::{library_file_name, open_shipped_game};

fn main() -> ExitCode {
    let opened = || -> Result<_> {
        let data = executable_folder().join(PACKAGE_DATA_FOLDER_NAME);
        let project = GameProject::read(&data)?;
        let text = std::fs::read_to_string(data.join(PROJECT_FILE)).unwrap_or_default();
        let library = executable_folder().join(library_file_name(&project.name));
        Ok((open_shipped_game(&library)?, text))
    };
    match opened() {
        Ok((game, project)) => run_game(game, &project),
        Err(error) => {
            show_error(&error.message);
            ExitCode::FAILURE
        }
    }
}
