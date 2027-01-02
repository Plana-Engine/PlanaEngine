//! One run of the engine, from its options to its exit code.

use std::ffi::OsString;
use std::path::Path;
use std::process::ExitCode;

use plana_agent::EditorCommands;
use plana_agent::content_check::check_content;
use plana_agent::launch::{FrameRun, RunEnd};
use plana_agent::server::AgentServer;
use plana_core::error::{Error, Result};
use plana_core::logging::History;
use plana_launch::player::report_content_check;
use plana_platform::disk::{path_text, real_path};
use plana_platform::file_system::FileSystem;
use plana_platform::known_games::KnownGames;
use plana_platform::process::executable_folder;
use plana_runtime::runtime::Runtime;
use plana_runtime::shader_cooking::cook_shaders;

use crate::cooking::cook_changed_content;
use crate::editing::EditedProgram;
use crate::film::Film;
use crate::game::{GameFolder, OpenGame, TEMPLATE, find_game, find_samples_folder, test_game};
use crate::new_game::{add_code, make_game};
use crate::options::DevelopmentOptions;
use crate::package::{build_of_content, cook_levels, package_game};

const BAD_OPTIONS: u8 = 2;
const REQUEST_FAILED: u8 = 5;

fn open_game(game: &GameFolder, options: &DevelopmentOptions) -> Result<OpenGame> {
    if options.cook_levels.is_some() {
        game.open_shipped()
    } else {
        game.open(options.edit.editor)
    }
}

/// `arguments` start with the name of the program. `--help` lists what each exit code means.
pub fn run(arguments: Vec<OsString>) -> ExitCode {
    let options = match DevelopmentOptions::read(&arguments) {
        Ok(options) => options,
        Err(answer) => {
            // A console that is gone cannot show it either way.
            let _ = answer.print();
            return ExitCode::from(answer.exit_code() as u8);
        }
    };
    options.play.apply_log_levels();
    let fail = |message: &str, exit_code| {
        options.edit.tell_that_it_ended(message);
        fail(message, exit_code)
    };
    if let Some(folder) = &options.task.new_game {
        let name = options.task.display_name.as_deref();
        let samples = find_samples_folder().ok_or_else(|| {
            let programs = path_text(&executable_folder());
            Error::not_found(format!(
                "a new game starts from samples/{TEMPLATE} of the engine, and neither {programs} nor a folder above it \
                 has samples/; this program may be older than the engine's files"
            ))
        });
        let made = samples.and_then(|games| make_game(&games.join(TEMPLATE), folder, name));
        return end_task(made.map(|folder| remember_game(&folder, KnownGames::remember)));
    }
    let folder = match options.game.as_deref().map(find_game).transpose() {
        Ok(folder) => folder,
        Err(error) => return fail(&error.message, BAD_OPTIONS),
    };
    if let Some(folder) = &folder {
        if options.task.add_code {
            return end_task(add_code(folder));
        }
        if let Some(output) = &options.task.package {
            return end_task(package_game(folder, output));
        }
        if options.task.test {
            return match test_game(folder) {
                Ok(true) => ExitCode::SUCCESS,
                Ok(false) => fail("the tests of the game did not pass", 1),
                Err(error) => fail(&error.message, 1),
            };
        }
    }
    if let Some(game) = folder.as_ref().filter(|game| game.is_outside) {
        let remember = if options.edit.editor {
            KnownGames::put_first
        } else {
            KnownGames::remember
        };
        remember_game(&game.path, remember);
    }
    let opened = folder.as_ref().map(|game| open_game(game, &options));
    let (library, game) = match opened.transpose() {
        Ok(opened) => opened.map(|open| (open.library, open.game)).unzip(),
        Err(error) => return fail(&error.message, BAD_OPTIONS),
    };
    let config = match options.runtime_config(folder.as_ref()) {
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
    if let (Some(build), Some(folder)) = (&options.cook_levels, &folder) {
        let built_game = build_of_content(build, folder);
        return end_task(cook_levels(config, game, build, &built_game));
    }
    let requests = match options.agents.read_requests() {
        Ok(requests) => requests,
        Err(error) => return fail(&error.message, BAD_OPTIONS),
    };
    let history = History::new(History::DEFAULT_CAPACITY);
    let run_before = options.edit.wait_for_run_before(options.ends_by_itself());
    let is_cooked = cook_changed_content(&options.play, folder.as_ref());
    let program = EditedProgram {
        game: folder.zip(library),
        run_before,
        agent_port: None,
        ends_by_itself: options.ends_by_itself(),
        arguments,
    };
    let has_broken_asset = options.play.content_check && !is_cooked;
    let done = Runtime::new(config, game).and_then(|runtime| {
        let commands = EditorCommands::new(runtime, history);
        do_work(commands, &options, &requests, program)
    });
    if done.is_ok() && has_broken_asset {
        return fail("Some assets are wrong: what the cooker says above", 1);
    }
    done.unwrap_or_else(|error| fail(&error.message, 1))
}

/// For the lists of the launcher and the Editor.
fn remember_game(game: &Path, remember: impl FnOnce(&KnownGames, &Path) -> Result<()>) {
    let Some(known) = KnownGames::of_this_person() else {
        return;
    };
    if let Err(error) = remember(&known, &real_path(game)) {
        log::warn!("The launcher may not list the game: {}", error.message);
    }
}

fn end_task(done: Result<()>) -> ExitCode {
    done.map_or_else(|error| fail(&error.message, 1), |()| ExitCode::SUCCESS)
}

fn fail(message: &str, exit_code: u8) -> ExitCode {
    log::error!("{message}");
    ExitCode::from(exit_code)
}

fn do_work(
    mut commands: EditorCommands,
    options: &DevelopmentOptions,
    requests: &[String],
    mut program: EditedProgram,
) -> Result<ExitCode> {
    if options.play.content_check {
        let files = check_content(&commands);
        return Ok(report_content_check(&files));
    }
    // Editing and diagnostic requests must still be available for a broken game.
    if !options.edit.editor && !options.agents.runs_on_request() {
        let runtime = commands.runtime();
        runtime.validate_play_content(runtime.scene_path())?;
    }
    options.play.start_multiplayer(commands.runtime_mut())?;
    // The agent port of the Editor before this one is free afterwards.
    options.edit.take_over();
    let agents = &options.agents;
    let server = agents.start_server(&mut commands, options.mode())?;
    program.agent_port = server.as_ref().map(AgentServer::port);
    let editor = options.edit.start_editor(&mut commands, program)?;
    let end = match &options.write_movie {
        None => agents.run(&mut commands, requests, options.frame_run()),
        Some(folder) => shoot_film(&mut commands, options, requests, folder),
    };
    drop(server);
    if let Some(editor) = editor {
        editor.stop(&mut commands);
    }
    Ok(match end? {
        RunEnd::Done => ExitCode::SUCCESS,
        RunEnd::RequestFailed => ExitCode::from(REQUEST_FAILED),
    })
}

/// The requests set up what it shows.
fn shoot_film(
    commands: &mut EditorCommands,
    options: &DevelopmentOptions,
    requests: &[String],
    folder: &Path,
) -> Result<RunEnd> {
    let film = Film::new(folder, options.play.frames, commands.runtime().config())?;
    let end = options.agents.run(commands, requests, FrameRun::Count(0))?;
    if end == RunEnd::Done {
        film.shoot(commands)?;
    }
    Ok(end)
}
