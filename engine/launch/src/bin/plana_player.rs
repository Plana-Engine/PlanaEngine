//! The program of a package that `plana --package` makes: it plays the game library beside it.
#![windows_subsystem = "windows"]

use std::path::Path;
use std::process::ExitCode;

use plana_core::error::Result;
use plana_core::logging;
use plana_launch::player::run_game;
use plana_launch::project::GameProject;
use plana_platform::crash::install_crash_handler;
use plana_platform::file_system::report_folder;
use plana_platform::log_file::{LogFile, LogLimits};
use plana_platform::pak::PACKAGE_DATA_FOLDER_NAME;
use plana_platform::platform::show_error;
use plana_platform::process::executable_folder;
use plana_runtime::game_library::{library_file_name, open_shipped_game};

fn main() -> ExitCode {
    let folder = executable_folder();
    let project = GameProject::read(&folder.join(PACKAGE_DATA_FOLDER_NAME));
    let name = project.as_ref().map_or("plana", |project| &project.name);
    let _log = start_reports(name, &folder);
    match project.and_then(|project| play(&project, &folder)) {
        Ok(exit) => exit,
        Err(error) => {
            log::error!("{}", error.message);
            show_error(&error.message);
            ExitCode::FAILURE
        }
    }
}

/// On the player's computer nobody sees a console, so the log and the crash reports are all that tells what went wrong.
fn start_reports(game: &str, folder: &Path) -> Option<LogFile> {
    logging::start();
    let crashes = report_folder(game, "crashes", folder);
    install_crash_handler(crashes.clone());
    let started = LogFile::start(&report_folder(game, "logs", folder), LogLimits::default());
    let log = started
        .inspect_err(|error| log::warn!("{}", error.message))
        .ok();
    log::info!(
        "'{game}' starts on {} {}; crash reports go to '{}'",
        std::env::consts::OS,
        std::env::consts::ARCH,
        crashes.display()
    );
    log
}

fn play(project: &GameProject, folder: &Path) -> Result<ExitCode> {
    let game = open_shipped_game(&folder.join(library_file_name(&project.name)))?;
    Ok(run_game(std::env::args_os(), game, project))
}
