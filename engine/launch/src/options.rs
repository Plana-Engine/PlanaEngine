//! The options every program of the engine has, as its command line gives them.

use std::num::NonZeroU32;
use std::path::PathBuf;

use clap::Args;
use plana_core::bail;
use plana_core::error::Result;
use plana_core::logging::{self, Level, parse_level};
use plana_gameplay::multiplayer::HostGameRequest;
use plana_platform::file_system::FileSystemConfig;
use plana_platform::platform::{PlatformConfig, PlatformMode, WindowDescription};
use plana_runtime::config::{RuntimeConfig, UiConfig};
use plana_runtime::runtime::Runtime;

use crate::project::GameProject;

pub const WINDOW: &str = "Window and rendering";
pub const CONTENT: &str = "Scene and content";
pub const FRAMES: &str = "Frames, determinism and logging";
pub const MULTIPLAYER: &str = "Multiplayer";

/// `Physics=debug`, or `debug` for every category.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct LogLevelOverride {
    pub category: Option<String>,
    pub level: Level,
}

#[derive(Args, Clone, Debug)]
pub struct PlayOptions {
    /// Open a window. A program does so by itself unless told to run on its own, as with --frames
    #[arg(long, help_heading = WINDOW)]
    pub window: bool,
    /// Open the window maximized, as it is without a size
    #[arg(long, help_heading = WINDOW)]
    pub maximized: bool,
    /// Width of the window [default: 1280]
    #[arg(long, value_name = "PX", help_heading = WINDOW)]
    pub width: Option<NonZeroU32>,
    /// Height of the window [default: 720]
    #[arg(long, value_name = "PX", help_heading = WINDOW)]
    pub height: Option<NonZeroU32>,

    /// Scene to open: engine://..., game://... or a .scene.json path [default: the game's default scene]
    #[arg(long, value_parser = parse_scene, help_heading = CONTENT)]
    pub scene: Option<String>,
    /// Folder behind engine:// [default: the content/ found next to the program]
    #[arg(long, value_name = "DIR", help_heading = CONTENT)]
    pub content_root: Option<PathBuf>,
    /// Folder behind game:// [default: the content/ of the game's project]
    #[arg(long, value_name = "DIR", help_heading = CONTENT)]
    pub game_content_root: Option<PathBuf>,
    /// Language of the UI: its localization/<CODE>.json string tables [default: the player's, if the game has it]
    #[arg(long, value_name = "CODE", help_heading = CONTENT)]
    pub language: Option<String>,
    /// Read every JSON file of engine:// and game:// as the game would, print each wrong one with the field and the
    /// names it may have, also each wrong content path in the code of the game, and exit (1 when a file is wrong). Loads no scene
    #[arg(long, help_heading = CONTENT)]
    pub content_check: bool,

    /// Run N frames and exit; 0 runs until the game quits [default: 0 in a window or a multiplayer game, else 1]
    #[arg(long, value_name = "N", help_heading = FRAMES)]
    pub frames: Option<u64>,
    /// Seed of the simulation's random numbers, decimal or 0x hex. Without it every play in a window draws a new one
    /// and logs it; runs without a window or with --frames repeat one fixed seed
    #[arg(long, value_name = "U64", value_parser = parse_seed, help_heading = FRAMES)]
    pub seed: Option<u64>,
    /// Lowest log level kept: 'debug' for every category or 'Physics=debug' for one (repeatable) [default: info]
    #[arg(long, value_name = "[CATEGORY=]LEVEL", value_parser = parse_log_level, help_heading = FRAMES)]
    pub log_level: Vec<LogLevelOverride>,

    /// Host a multiplayer game on this UDP port (0 = any free port, logged)
    #[arg(long, value_name = "PORT", help_heading = MULTIPLAYER)]
    pub host: Option<u16>,
    /// Join the multiplayer game at this IP address: 192.168.0.5, 192.168.0.5:7777 or localhost
    #[arg(long, value_name = "ADDRESS", conflicts_with = "host", help_heading = MULTIPLAYER)]
    pub join: Option<String>,
    /// Host a multiplayer game on this UDP port without a window and without a player of its own, until it is stopped.
    /// Everyone joins it with --join
    #[arg(long, value_name = "PORT", conflicts_with_all = ["host", "join", "window"], help_heading = MULTIPLAYER)]
    pub server: Option<u16>,
}

fn parse_scene(text: &str) -> std::result::Result<String, &'static str> {
    if text.ends_with(".json") {
        Ok(text.to_owned())
    } else {
        Err("a scene is a file: engine://..., game://... or a path ending in .json")
    }
}

fn parse_seed(text: &str) -> std::result::Result<u64, std::num::ParseIntError> {
    match text.strip_prefix("0x").or(text.strip_prefix("0X")) {
        Some(digits) => u64::from_str_radix(digits, 16),
        None => text.parse(),
    }
}

fn parse_log_level(text: &str) -> std::result::Result<LogLevelOverride, String> {
    let (category, level) = match text.split_once('=') {
        Some((category, level)) => (Some(category.to_owned()), level),
        None => (None, text),
    };
    let level = parse_level(level)
        .ok_or_else(|| format!("'{level}' is none of error, warn, info, debug, trace"))?;
    Ok(LogLevelOverride { category, level })
}

impl PlayOptions {
    /// Whether it ends by itself, looks at files only or only serves others, which needs no window.
    pub fn runs_on_its_own(&self) -> bool {
        self.frames.is_some() || self.content_check || self.server.is_some()
    }

    pub fn is_multiplayer(&self) -> bool {
        self.host.is_some() || self.join.is_some() || self.server.is_some()
    }

    /// `None` runs until the game quits.
    pub fn frame_count(&self, mode: PlatformMode) -> Option<u64> {
        let runs_on = mode == PlatformMode::Window || self.is_multiplayer();
        let count = self.frames.unwrap_or(u64::from(!runs_on));
        (count > 0).then_some(count)
    }

    pub fn apply_log_levels(&self) {
        // The level of all replaces those of the categories, so it goes first.
        let mut overrides: Vec<_> = self.log_level.iter().collect();
        overrides.sort_by_key(|it| it.category.is_some());
        for LogLevelOverride { category, level } in overrides {
            match category {
                Some(category) => logging::set_category_level(category, level.to_level_filter()),
                None => logging::set_level(level.to_level_filter()),
            }
        }
    }

    /// How the engine starts, of a game or, with `None`, empty.
    pub fn runtime_config(
        &self,
        project: Option<&GameProject>,
        mode: PlatformMode,
    ) -> Result<RuntimeConfig> {
        let has_window = mode == PlatformMode::Window;
        if self.maximized && !has_window {
            bail!("--maximized needs --window");
        }
        let has_size = self.width.is_some() || self.height.is_some();
        let window = WindowDescription::default();
        let default = RuntimeConfig::default();
        let is_played = (has_window || self.server.is_some()) && self.frame_count(mode).is_none();
        let ui = project.map_or_else(UiConfig::default, |project| UiConfig {
            languages: project.languages.clone(),
            default_language: project.default_language.clone(),
            reference_width_pixels: project.ui_reference_width_pixels,
            reference_height_pixels: project.ui_reference_height_pixels,
            ..UiConfig::default()
        });
        Ok(RuntimeConfig {
            platform: PlatformConfig {
                mode,
                window: WindowDescription {
                    title: project.map_or(window.title, |project| project.display_name.clone()),
                    width: self.width.map_or(window.width, NonZeroU32::get),
                    height: self.height.map_or(window.height, NonZeroU32::get),
                    maximized: self.maximized || (has_window && !self.window && !has_size),
                    ..WindowDescription::default()
                },
            },
            files: FileSystemConfig {
                content_root: self.content_root.clone(),
                game_content_root: self.game_content_root.clone(),
                game_name: project.map_or_else(String::new, |project| project.name.clone()),
                ..default.files
            },
            // A wrong first scene is one of the files to report, not a reason to stop before the check.
            scene: self
                .scene
                .clone()
                .or_else(|| project.map(|project| project.default_scene.clone()))
                .filter(|_| !self.content_check),
            ui: UiConfig {
                language: self.language.clone(),
                ..ui
            },
            tick_hz: project.map_or(default.tick_hz, |project| project.tick_hz),
            is_server: self.server.is_some(),
            random_seed: self.seed.or(default.random_seed.filter(|_| !is_played)),
            ..default
        })
    }

    /// Opens or enters the multiplayer game, when one is named.
    pub fn start_multiplayer(&self, runtime: &mut Runtime) -> Result<()> {
        if let Some(port) = self.host.or(self.server) {
            runtime.host_game(port, HostGameRequest::default().max_players)?;
        }
        if let Some(address) = &self.join {
            runtime.join_game(address)?;
        }
        Ok(())
    }
}
