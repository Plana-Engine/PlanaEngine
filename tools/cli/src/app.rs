//! One run of the engine, from its options to its exit code.

use std::ffi::OsString;
use std::process::ExitCode;

use clap::Parser as _;
use plana_agent::EditorCommands;
use plana_agent::launch::{FrameRun, RunEnd};
use plana_core::error::Result;
use plana_core::logging::History;
use plana_launch::player::report_content_check;
use plana_platform::disk::path_text;
use plana_platform::file_system::FileSystem;
use plana_runtime::runtime::Runtime;
use plana_runtime::shader_cooking::cook_shaders;

use crate::cooking::cook_changed_content;
use crate::film::Film;
use crate::game::open_game;
use crate::options::DevelopmentOptions;

const BAD_OPTIONS: u8 = 2;
const REQUEST_FAILED: u8 = 5;

/// `arguments` start with the name of the program. `--help` lists what each exit code means.
pub fn run(arguments: Vec<OsString>) -> ExitCode {
    let options = match DevelopmentOptions::try_parse_from(arguments) {
        Ok(options) => options,
        Err(answer) => {
            // A console that is gone cannot show it either way.
            let _ = answer.print();
            return ExitCode::from(answer.exit_code() as u8);
        }
    };
    options.play.apply_log_levels();
    let game = match options.game.as_deref().map(open_game).transpose() {
        Ok(game) => game,
        Err(error) => return fail(&error.message, BAD_OPTIONS),
    };
    let (game, project) = game.map(|open| (open.game, open.project)).unzip();
    let config = match options.runtime_config(project.as_ref()) {
        Ok(config) => config,
        Err(error) => return fail(&error.message, BAD_OPTIONS),
    };
    if let Some(folder) = &options.cook_shaders {
        return match cook_shaders(&FileSystem::open(&config.files), folder) {
            Ok(count) => {
                log::info!("{count} shaders are in {}", path_text(folder));
                ExitCode::SUCCESS
            }
            Err(error) => fail(&error.message, 1),
        };
    }
    let requests = match options.agents.read_requests() {
        Ok(requests) => requests,
        Err(error) => return fail(&error.message, BAD_OPTIONS),
    };
    let history = History::new(History::DEFAULT_CAPACITY);
    cook_changed_content(&options);
    let done = Runtime::new(config, game).and_then(|runtime| {
        let commands = EditorCommands::new(runtime, history);
        do_work(commands, &options, &requests)
    });
    done.unwrap_or_else(|error| fail(&error.message, 1))
}

fn fail(message: &str, exit_code: u8) -> ExitCode {
    log::error!("{message}");
    ExitCode::from(exit_code)
}

fn do_work(
    mut commands: EditorCommands,
    options: &DevelopmentOptions,
    requests: &[String],
) -> Result<ExitCode> {
    if options.play.content_check {
        let files = commands.runtime_mut().check_content();
        return Ok(report_content_check(&files));
    }
    options.play.start_multiplayer(commands.runtime_mut())?;
    let agents = &options.agents;
    let _server = agents.start_server(&mut commands, options.mode())?;
    let end = match &options.write_movie {
        None => agents.run(&mut commands, requests, options.frame_run())?,
        Some(folder) => {
            let film = Film::new(folder, options.play.frames, commands.runtime().config())?;
            let end = agents.run(&mut commands, requests, FrameRun::Count(0))?;
            if end == RunEnd::Done {
                film.shoot(&mut commands)?;
            }
            end
        }
    };
    Ok(match end {
        RunEnd::Done => ExitCode::SUCCESS,
        RunEnd::RequestFailed => ExitCode::from(REQUEST_FAILED),
    })
}
