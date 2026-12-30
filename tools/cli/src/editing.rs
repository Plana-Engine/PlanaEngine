//! The Editor of this program: its options, and how it starts and starts again.

use std::ffi::OsString;
use std::path::PathBuf;
use std::time::Duration;

use clap::Args;
use log::warn;
use plana_agent::EditorCommands;
use plana_core::bail;
use plana_core::error::Result;
use plana_editor::next_run::{take_over, wait_for_old_engine};
use plana_editor::panels::RunBefore;
use plana_editor::preferences::default_preferences_file;
use plana_editor::{ChatOptions, EditorOptions, ProgramStart, RebuildOptions, RunningEditor};
use plana_launch::options::WINDOW;
use plana_platform::crash::set_crash_notice;
use plana_platform::known_games::KnownGames;
use plana_platform::platform::show_error;
use plana_platform::process::wait_for_process_exit;
use plana_runtime::game_library::GameLibrary;

use crate::game::{GameFolder, find_samples_folder};

#[derive(Args, Clone, Debug, Default)]
pub struct EditOptions {
    /// Edit the scene in a window
    #[arg(long, conflicts_with = "server", help_heading = WINDOW)]
    pub editor: bool,

    // The Editor passes the rest to the next one that it starts.
    /// Folder of the AI chat, with the unsaved edits.
    #[arg(long, value_name = "DIR", hide = true, requires = "editor")]
    pub ai_chat_dir: Option<PathBuf>,
    /// Process of the Editor that crashed.
    #[arg(long, value_name = "PROCESS", hide = true, requires = "editor")]
    pub after_crash: Option<u32>,
    /// Process of the Editor that built this one.
    #[arg(long, value_name = "PROCESS", hide = true, requires = "editor")]
    pub after_restart: Option<u32>,
    /// Process of the Editor of another game, which closes once this one is up.
    #[arg(long, value_name = "PROCESS", hide = true, requires = "editor")]
    pub takes_over: Option<u32>,
}

/// What the Editor knows of the program around it.
pub struct EditedProgram {
    /// Those of the command line, with the program's name.
    pub arguments: Vec<OsString>,
    pub game: Option<(GameFolder, GameLibrary)>,
    pub run_before: RunBefore,
    pub agent_port: Option<u16>,
    /// It reports a crash and stops, as whoever started it waits for its end.
    pub ends_by_itself: bool,
}

impl EditOptions {
    /// Before anything that an Editor which still runs may hold.
    pub fn wait_for_run_before(&self, ends_by_itself: bool) -> RunBefore {
        const LONGEST_REPORT: Duration = Duration::from_secs(30);
        if self.editor && !ends_by_itself {
            set_crash_notice("The Editor stopped because of an error.".to_owned());
        }
        if let Some(process) = self.after_crash
            && !wait_for_process_exit(process, LONGEST_REPORT)
        {
            warn!("The crashed process {process} has not ended; its agent port may be taken");
        }
        RunBefore {
            crashed_process: self.after_crash,
            had_to_be_stopped: self.after_restart.is_some_and(wait_for_old_engine),
        }
    }

    /// The scene is open.
    pub fn take_over(&self) {
        if let Some(process) = self.takes_over {
            take_over(process);
        }
    }

    /// An Editor that another one started has no console where a person would see why it is gone.
    pub fn tell_that_it_ended(&self, reason: &str) {
        if self.after_crash.is_some() {
            show_error(&format!(
                "The Editor could not start again after a crash: {reason}\n\nThe unsaved edits are kept. The next \
                 start of the Editor offers them."
            ));
        } else if self.after_restart.is_some() {
            show_error(&format!(
                "The Editor could not start again with the new code: {reason}"
            ));
        }
    }

    /// `None` when the engine runs without it.
    pub fn start_editor(
        &self,
        commands: &mut EditorCommands,
        program: EditedProgram,
    ) -> Result<Option<RunningEditor>> {
        if !self.editor {
            return Ok(None);
        }
        if !commands.runtime().has_graphics() {
            bail!("the Editor needs a graphics card that the engine can draw with");
        }
        let mut chat = ChatOptions::of_this_program();
        if let Some(folder) = &self.ai_chat_dir {
            chat.folder.clone_from(folder);
        }
        let mut packages = vec!["plana".to_owned(), "plana_cooker".to_owned()];
        let (game, mut game_library) = program.game.unzip();
        let outside_game = match game {
            Some(game) if game.is_outside => {
                // The agent works there, and changes nothing of the engine.
                chat.repository = Some(game.path.clone());
                // Once the game gets code of its own, that is another library than the template's, which needs a restart.
                if !game.has_outside_code() {
                    game_library = None;
                }
                Some(game.path)
            }
            game => {
                packages.extend(game.map(|game| game.project.name));
                None
            }
        };
        let rebuild = RebuildOptions {
            packages,
            game_library,
            outside_game,
        };
        let mut arguments = program.arguments.into_iter();
        let called = arguments.next().unwrap_or_default();
        let options = EditorOptions {
            starts_paused: true,
            preferences_file: default_preferences_file(),
            run_before: program.run_before,
            start: Some(ProgramStart {
                program: std::env::current_exe().unwrap_or_else(|_| called.into()),
                arguments: arguments
                    .map(|argument| argument.to_string_lossy().into_owned())
                    .collect(),
                agent_port: program.agent_port,
                samples_folder: find_samples_folder(),
                known_games: KnownGames::of_this_person(),
            }),
            starts_after_crash: !program.ends_by_itself,
            // An installed engine has no code to build.
            rebuild: chat.repository.is_some().then_some(rebuild),
            chat: Some(chat),
        };
        RunningEditor::start(commands, options).map(Some)
    }
}
