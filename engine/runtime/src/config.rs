use std::path::PathBuf;

use plana_core::bail;
use plana_core::error::Result;
use plana_core::pacing::{DEFAULT_TICK_HZ, FixedStepper};
use plana_core::person_id::PersonId;
use plana_gameplay::player::MAX_PLAYER_SLOTS;
use plana_platform::file_system::FileSystemConfig;
use plana_platform::platform::{PlatformConfig, PlatformMode};
use plana_rhi::VSync;
use plana_ui::ENGINE_CONTENT_LANGUAGE;

/// Of the engine's cooked assets.
pub const ENGINE_MANIFEST: &str = "engine://cooked/asset_manifest.json";
/// Of the game's cooked assets.
pub const GAME_MANIFEST: &str = "game://cooked/asset_manifest.json";
pub const DEFAULT_RANDOM_SEED: u64 = 0x504C_414E_415F_4D30;
const TICK_HZ: std::ops::RangeInclusive<u32> = 10..=240;

/// How much time a frame takes when nobody watches. A window always runs in real time.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub enum HeadlessClock {
    /// Every frame is one tick.
    #[default]
    OneTickPerFrame,
    /// Every frame takes this long, so that a run draws between ticks and comes out the same again.
    FrameSec(f64),
    RealTime,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum InputRecording {
    Off,
    /// The play can be saved as a replay.
    Input,
    /// It can also be rewound without playing it from the start.
    #[default]
    InputAndKeyframes,
}

/// What a game that quits ends.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum GameQuit {
    #[default]
    Program,
    /// The Editor goes back to the scene as it was before the play.
    Play,
}

/// Whether the engine draws.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum GraphicsMode {
    Off,
    /// Into the window. Without a window nothing is drawn, and a graphics card that cannot be used is no error.
    #[default]
    InWindow,
    /// Without a window too, for captures. The engine does not start when it cannot draw.
    Required,
}

#[derive(Clone, Debug, Default)]
pub struct GraphicsConfig {
    pub mode: GraphicsMode,
    pub vsync: VSync,
    /// Checks every use of the graphics card, which is slow.
    pub validation: bool,
    /// Keeps what was compiled for the next start. `None` takes the one of the engine on this machine.
    pub cache_folder: Option<PathBuf>,
}

/// How the game's UI starts.
#[derive(Clone, Debug)]
pub struct UiConfig {
    /// Open from the start on.
    pub screen: Option<String>,
    /// The one the player chose.
    pub language: Option<String>,
    /// Those the game has texts in.
    pub languages: Vec<String>,
    /// Of texts that a language lacks, and the language itself where the game has none that the player knows.
    pub default_language: String,
    /// The size of the view that the screens are made for.
    pub reference_width_pixels: u32,
    pub reference_height_pixels: u32,
}

impl Default for UiConfig {
    fn default() -> Self {
        Self {
            screen: None,
            language: None,
            languages: vec![ENGINE_CONTENT_LANGUAGE.to_owned()],
            default_language: ENGINE_CONTENT_LANGUAGE.to_owned(),
            reference_width_pixels: 1920,
            reference_height_pixels: 1080,
        }
    }
}

#[derive(Clone, Debug)]
pub struct RuntimeConfig {
    pub platform: PlatformConfig,
    pub files: FileSystemConfig,
    /// Those that exist are read.
    pub asset_manifests: Vec<String>,
    pub scene: Option<String>,
    pub ui: UiConfig,
    pub graphics: GraphicsConfig,
    pub tick_hz: u32,
    pub max_ticks_per_frame: u32,
    pub headless_clock: HeadlessClock,
    /// `None` picks another one in each run.
    pub random_seed: Option<u64>,
    /// Who plays; `None` takes the profile of this machine, which only a run with a window makes.
    pub person: Option<PersonId>,
    /// Nobody plays at this machine: it only hosts for others.
    pub is_server: bool,
    pub input_recording: InputRecording,
    pub game_quit: GameQuit,
    /// Reads content files again that change while the engine runs. So a tuning file with a mistake does not keep it
    /// from starting.
    pub hot_reload: bool,
    /// The cooker for models, images and sounds that change while the engine runs. `None` takes the one beside the
    /// program in a run with a window.
    pub asset_cooker: Option<PathBuf>,
    /// An Editor opens an empty world, so that the person can repair the scene or pick another one.
    pub starts_empty_if_scene_is_broken: bool,
}

impl Default for RuntimeConfig {
    fn default() -> Self {
        Self {
            platform: PlatformConfig::default(),
            files: FileSystemConfig::default(),
            asset_manifests: vec![ENGINE_MANIFEST.to_owned(), GAME_MANIFEST.to_owned()],
            scene: None,
            ui: UiConfig::default(),
            graphics: GraphicsConfig::default(),
            tick_hz: DEFAULT_TICK_HZ,
            max_ticks_per_frame: FixedStepper::MAX_TICKS_PER_FRAME,
            headless_clock: HeadlessClock::default(),
            random_seed: Some(DEFAULT_RANDOM_SEED),
            person: None,
            is_server: false,
            input_recording: InputRecording::default(),
            game_quit: GameQuit::default(),
            hot_reload: true,
            asset_cooker: None,
            starts_empty_if_scene_is_broken: false,
        }
    }
}

impl RuntimeConfig {
    pub fn check(&self) -> Result<()> {
        if !TICK_HZ.contains(&self.tick_hz) {
            let (least, most) = (TICK_HZ.start(), TICK_HZ.end());
            bail!(
                "fixed tick rate {} Hz is outside {least}..{most} Hz",
                self.tick_hz
            );
        }
        Ok(())
    }

    pub fn has_window(&self) -> bool {
        self.platform.mode == PlatformMode::Window
    }
    /// The nearest number of people who can play at this machine.
    pub fn possible_local_players(&self, count: u32) -> u32 {
        if self.is_server {
            0
        } else {
            count.clamp(1, MAX_PLAYER_SLOTS as u32)
        }
    }
    pub fn tick_sec(&self) -> f64 {
        1.0 / f64::from(self.tick_hz)
    }
    /// `None` in real time.
    pub fn fixed_frame_sec(&self) -> Option<f64> {
        match self.headless_clock {
            _ if self.has_window() => None,
            HeadlessClock::OneTickPerFrame => Some(self.tick_sec()),
            HeadlessClock::FrameSec(frame_sec) => Some(frame_sec),
            HeadlessClock::RealTime => None,
        }
    }
}
