//! One run of the engine, from its options to its exit code.

use std::ffi::OsString;
use std::process::ExitCode;

use clap::Parser as _;
use plana_core::error::Result;
use plana_launch::player::report_content_check;
use plana_runtime::runtime::Runtime;

use crate::cooking::cook_changed_content;
use crate::game::open_game;
use crate::options::DevelopmentOptions;

const BAD_OPTIONS: u8 = 2;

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
    cook_changed_content(options.game.as_deref());
    let started = Runtime::new(config, game);
    match started.and_then(|mut runtime| do_work(&mut runtime, &options)) {
        Ok(exit) => exit,
        Err(error) => fail(&error.message, 1),
    }
}

fn fail(message: &str, exit_code: u8) -> ExitCode {
    log::error!("{message}");
    ExitCode::from(exit_code)
}

fn do_work(runtime: &mut Runtime, options: &DevelopmentOptions) -> Result<ExitCode> {
    if options.play.content_check {
        return Ok(report_content_check(&runtime.check_content()));
    }
    options.play.start_multiplayer(runtime)?;
    match options.play.frame_count(options.mode()) {
        Some(count) => _ = runtime.step_frames(count)?,
        None => runtime.run()?,
    }
    Ok(ExitCode::SUCCESS)
}
