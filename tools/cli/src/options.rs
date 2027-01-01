use std::ffi::OsString;
use std::num::NonZeroU32;
use std::path::PathBuf;

use clap::error::ErrorKind;
use clap::parser::ValueSource;
use clap::{ArgMatches, Args, Command, CommandFactory as _, FromArgMatches as _, Parser};
use plana_agent::launch::{AgentOptions, FrameRun};
use plana_core::bail;
use plana_core::error::Result;
use plana_core::person_id::PersonId;
use plana_core::uuid::Uuid;
use plana_launch::options::{CONTENT, FRAMES, MULTIPLAYER, PlayOptions, WINDOW};
use plana_platform::file_system::FileSystemConfig;
use plana_platform::platform::PlatformMode;
use plana_runtime::config::{
    GameQuit, GraphicsConfig, GraphicsMode, HeadlessClock, RuntimeConfig, UiConfig,
};

use crate::editing::EditOptions;
use crate::game::GameFolder;

const PROJECT: &str = "Game projects";
const TASKS: [&str; 4] = ["new_game", "add_code", "package", "test"];
/// All that a task heeds; it would silently leave out the rest.
const USED_BY_TASKS: [&str; 3] = ["game", "display_name", "log_level"];
const EXIT_CODES: &str = "\
Exit codes:
  0  done
  1  the engine failed to start or run, --content-check found a wrong file, a shader did not compile, or a
     game was not made or packaged
  2  bad options
  5  a request of --rpc or --rpc-file failed, or its result says \"passed\": false";

/// Opens a game, or the engine without one, in a maximized window.
#[derive(Clone, Debug, Parser)]
#[command(name = "plana", after_help = EXIT_CODES,
    group(clap::ArgGroup::new("agent_requests").args(["rpc", "rpc_file", "mcp", "agent_port"]).multiple(true).conflicts_with("content_check")))]
pub struct DevelopmentOptions {
    /// Game to open: the name of a folder in samples/, or the path of a game's folder anywhere, whose code is built first.
    /// Without one, an empty world
    #[arg(long, value_name = "NAME|DIR")]
    pub game: Option<String>,
    #[command(flatten)]
    pub task: ProjectTask,
    #[command(flatten)]
    pub play: PlayOptions,

    /// Draw without a window too, for pictures that agents ask for
    #[arg(long, help_heading = WINDOW)]
    pub render: bool,
    /// Write a film: every frame as <DIR>/frame_NNNNNN.png, audio.wav and movie.json, all at --frame-rate and without a
    /// window. Runs after the requests of --rpc, --frames long [default: 15 s]. For an MP4:
    /// python scripts/capture/encode_movie.py <DIR>
    #[arg(long, value_name = "DIR", conflicts_with_all = ["window", "editor", "content_check", "mcp"], help_heading = WINDOW)]
    pub write_movie: Option<PathBuf>,

    /// UI screen to show (a .ui.json under engine:// or game://); saving the file shows the change at once. Needs a
    /// window or --render
    #[arg(long, value_name = "SCREEN", value_parser = parse_ui_screen, help_heading = CONTENT)]
    pub ui_screen: Option<String>,
    /// Folder behind the writable capture/ mount [default: <repo>/scratch/captures]
    #[arg(long, value_name = "DIR", help_heading = CONTENT)]
    pub capture_dir: Option<PathBuf>,
    /// Folder behind the writable save/ mount [default: <repo>/scratch/saves/<game>]
    #[arg(long, value_name = "DIR", help_heading = CONTENT)]
    pub save_dir: Option<PathBuf>,
    /// Do not watch content files (benchmarks; shipping games never watch them)
    #[arg(long, help_heading = CONTENT)]
    pub no_hot_reload: bool,
    /// Only compile the shaders of the engine and of the game's materials into this folder, for a package
    #[arg(long, value_name = "DIR", help_heading = CONTENT)]
    pub cook_shaders: Option<PathBuf>,
    /// Only make the far views and the navigation of the --game's scenes, from the cooked content in this folder and into
    /// it, for a package
    #[arg(long, value_name = "DIR", requires = "game", help_heading = CONTENT)]
    pub cook_levels: Option<PathBuf>,

    /// Frames per second of a run without a window [default: the tick rate]. Another rate draws frames between ticks
    #[arg(long, value_name = "HZ", conflicts_with_all = ["window", "editor"], help_heading = FRAMES)]
    pub frame_rate: Option<NonZeroU32>,
    /// Without a window, run on by the real clock as a game does in its window, but as fast as it can (benchmarks)
    #[arg(long, conflicts_with_all = ["window", "editor", "frame_rate"], help_heading = FRAMES)]
    pub real_time: bool,
    /// Simulation ticks per second instead of the game's fixed_tick_hz (10..240)
    #[arg(long, value_name = "HZ", help_heading = FRAMES)]
    pub tick_rate: Option<u32>,

    /// Play as the person of this name instead of this PC's own, to join a game from a second window on the same PC.
    /// The same name is the same person every time
    #[arg(long, value_name = "NAME", help_heading = MULTIPLAYER)]
    pub player: Option<String>,

    #[command(flatten)]
    pub edit: EditOptions,
    #[command(flatten)]
    pub agents: AgentOptions,
}

/// What is done to the folder of a game instead of playing it.
#[derive(Args, Clone, Debug, Default)]
pub struct ProjectTask {
    /// Only make a new game in this folder outside the engine's, whose name (snake_case) is the game's too. It needs no
    /// compiler: the engine's template plays it until --add-code
    #[arg(long, value_name = "DIR", conflicts_with = "game", help_heading = PROJECT)]
    pub new_game: Option<PathBuf>,
    /// The name that people see [default: that of the folder]
    #[arg(long, value_name = "NAME", requires = "new_game", help_heading = PROJECT)]
    pub display_name: Option<String>,
    /// Only give the game Rust code of its own: Cargo.toml and src/, which do what the template does
    #[arg(long, requires = "game", help_heading = PROJECT)]
    pub add_code: bool,
    /// Only make the game's package in this new folder: its program and its data, to copy to any PC
    #[arg(long, value_name = "DIR", requires = "game", help_heading = PROJECT)]
    pub package: Option<PathBuf>,
    /// Only run the tests of the game's own code: those in tests/all/main.rs and those in src
    #[arg(long, requires = "game", help_heading = PROJECT)]
    pub test: bool,
}

fn parse_ui_screen(text: &str) -> std::result::Result<String, &'static str> {
    if text.ends_with(".ui.json") {
        Ok(text.to_owned())
    } else {
        Err("a screen is a file whose name ends in .ui.json")
    }
}

fn check_task_is_alone(
    command: &mut Command,
    given: &ArgMatches,
) -> std::result::Result<(), clap::Error> {
    let is_given = |id: &str| given.value_source(id) == Some(ValueSource::CommandLine);
    let Some(task) = TASKS.into_iter().find(|task| is_given(task)) else {
        return Ok(());
    };
    let other = command.get_arguments().find(|argument| {
        let id = argument.get_id().as_str();
        id != task && !USED_BY_TASKS.contains(&id) && is_given(id)
    });
    let Some(other) = other.and_then(|other| other.get_long()) else {
        return Ok(());
    };
    let message = format!(
        "--{} does only that, so --{other} would be left out; nothing was done. Run plana once for each, with \
         --game <DIR> once the game is made",
        task.replace('_', "-")
    );
    Err(command.error(ErrorKind::ArgumentConflict, message))
}

impl DevelopmentOptions {
    /// `arguments` start with the name of the program.
    pub fn read(
        arguments: impl IntoIterator<Item = impl Into<OsString> + Clone>,
    ) -> std::result::Result<Self, clap::Error> {
        let mut command = Self::command();
        let given = command.try_get_matches_from_mut(arguments)?;
        check_task_is_alone(&mut command, &given)?;
        Self::from_arg_matches(&given)
    }

    /// Its caller waits for the end.
    pub fn ends_by_itself(&self) -> bool {
        matches!(self.frame_run(), FrameRun::Count(_)) || self.agents.takes_requests()
    }

    pub fn mode(&self) -> PlatformMode {
        let runs_on_its_own = self.play.runs_on_its_own()
            || self.frame_rate.is_some()
            || self.real_time
            || self.draws_without_window()
            || self.agents.runs_on_request();
        let has_no_frames =
            self.play.content_check || self.cook_shaders.is_some() || self.cook_levels.is_some();
        let shows_window = self.play.window || self.edit.editor;
        if has_no_frames || (runs_on_its_own && !shows_window) {
            PlatformMode::Headless
        } else {
            PlatformMode::Window
        }
    }

    fn draws_without_window(&self) -> bool {
        self.render || self.write_movie.is_some()
    }

    pub fn frame_run(&self) -> FrameRun {
        let mode = self.mode();
        if self.real_time && self.play.frames.is_none() {
            return FrameRun::UntilQuit;
        }
        let runs_on = mode == PlatformMode::Window || self.play.is_multiplayer();
        if self.play.frames.is_none() && !runs_on && self.agents.runs_on_request() {
            return FrameRun::OnRequest;
        }
        let count = self.play.frame_count(mode);
        count.map_or(FrameRun::UntilQuit, FrameRun::Count)
    }

    pub fn runtime_config(&self, game: Option<&GameFolder>) -> Result<RuntimeConfig> {
        let mode = self.mode();
        let is_drawn = mode == PlatformMode::Window || self.draws_without_window();
        if self.ui_screen.is_some() && !is_drawn {
            bail!("--ui-screen needs --window or --render to show the screen");
        }
        let project = game.map(|game| &game.project);
        let config = self.play.runtime_config(project, mode)?;
        let outside = game.filter(|game| game.is_outside);
        let repeated_seed = RuntimeConfig::default()
            .random_seed
            .filter(|_| self.agents.takes_requests());
        Ok(RuntimeConfig {
            files: FileSystemConfig {
                capture_folder: self.capture_dir.clone(),
                save_folder: self.save_dir.clone(),
                game_folder: outside.map(|game| game.path.clone()),
                ..config.files
            },
            ui: UiConfig {
                screen: self.ui_screen.clone(),
                ..config.ui
            },
            graphics: GraphicsConfig {
                mode: if self.draws_without_window() {
                    GraphicsMode::Required
                } else {
                    GraphicsMode::InWindow
                },
                validation: cfg!(debug_assertions),
                ..config.graphics
            },
            game_quit: if self.edit.editor {
                GameQuit::Play
            } else {
                GameQuit::Program
            },
            hot_reload: !self.no_hot_reload,
            random_seed: config.random_seed.or(repeated_seed),
            tick_hz: self.tick_rate.unwrap_or(config.tick_hz),
            headless_clock: match self.frame_rate {
                Some(rate) => HeadlessClock::FrameSec(1.0 / f64::from(rate.get())),
                None if self.real_time => HeadlessClock::RealTime,
                None => config.headless_clock,
            },
            person: self
                .player
                .as_ref()
                .map(|name| PersonId(Uuid::from_name(&format!("plana://person/{name}")))),
            ..config
        })
    }
}
