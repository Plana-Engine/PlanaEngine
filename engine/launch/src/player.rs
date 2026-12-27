//! The program of a game that ships: the game and the engine in one file, without the tools that made it.

use std::ffi::OsString;
use std::process::ExitCode;

use clap::Parser;
use plana_core::error::Result;
use plana_core::logging;
use plana_gameplay::game::Game;
use plana_platform::crash::install_crash_handler;
use plana_platform::platform::{PlatformMode, show_error};
use plana_runtime::config::{InputRecording, RuntimeConfig};
use plana_runtime::runtime::{ContentCheck, Runtime};

use crate::options::PlayOptions;
use crate::project::GameProject;

/// Opens the game, maximized and on its first scene.
#[derive(Parser)]
#[command(name = "game")]
struct PlayerOptions {
    #[command(flatten)]
    play: PlayOptions,
}

/// All that the `main` of a game does. `project` is the text of its `plana_project.json`.
pub fn run_game(game: Box<dyn Game>, project: &str) -> ExitCode {
    install_crash_handler(None);
    logging::start();
    run_game_with(std::env::args_os(), game, project)
}

pub fn run_game_with(
    arguments: impl IntoIterator<Item = impl Into<OsString> + Clone>,
    game: Box<dyn Game>,
    project: &str,
) -> ExitCode {
    let options = match PlayerOptions::try_parse_from(arguments) {
        Ok(options) => options.play,
        Err(answer) => {
            // A console that is gone cannot show it either way.
            let _ = answer.print();
            return ExitCode::from(answer.exit_code() as u8);
        }
    };
    options.apply_log_levels();
    let mode = if options.window || !options.runs_on_its_own() {
        PlatformMode::Window
    } else {
        PlatformMode::Headless
    };
    match play(&options, mode, game, project) {
        Ok(exit) => exit,
        Err(error) => {
            log::error!("{}", error.message);
            if mode == PlatformMode::Window {
                show_error(&error.message);
            }
            ExitCode::FAILURE
        }
    }
}

fn play(
    options: &PlayOptions,
    mode: PlatformMode,
    game: Box<dyn Game>,
    project: &str,
) -> Result<ExitCode> {
    let project = GameProject::parse(project)?;
    let config = RuntimeConfig {
        input_recording: InputRecording::Off,
        hot_reload: false,
        ..options.runtime_config(Some(&project), mode)?
    };
    let mut runtime = Runtime::new(config, Some(game))?;
    if options.content_check {
        return Ok(report_content_check(&runtime.check_content()));
    }
    options.start_multiplayer(&mut runtime)?;
    match options.frame_count(mode) {
        Some(count) => _ = runtime.step_frames(count)?,
        None => runtime.run()?,
    }
    Ok(ExitCode::SUCCESS)
}

/// Prints a line for each wrong file. The exit code is a failure if there is one.
pub fn report_content_check(check: &ContentCheck) -> ExitCode {
    for problem in &check.problems {
        println!("{}: {}", problem.path, problem.message);
    }
    let (files, wrong) = (check.checked_files, check.problems.len());
    println!("{files} JSON files checked, {wrong} wrong");
    if check.problems.is_empty() {
        ExitCode::SUCCESS
    } else {
        ExitCode::FAILURE
    }
}
