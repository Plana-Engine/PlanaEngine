use plana_core::bail;
use plana_core::error::Result;
use plana_core::pacing::{DEFAULT_TICK_HZ, FixedStepper};
use plana_core::person_id::PersonId;
use plana_platform::file_system::FileSystemConfig;
use plana_platform::platform::{PlatformConfig, PlatformMode};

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

#[derive(Clone, Debug)]
pub struct RuntimeConfig {
    pub platform: PlatformConfig,
    pub files: FileSystemConfig,
    /// Those that exist are read.
    pub asset_manifests: Vec<String>,
    pub scene: Option<String>,
    pub tick_hz: u32,
    pub max_ticks_per_frame: u32,
    pub headless_clock: HeadlessClock,
    /// `None` picks another one in each run.
    pub random_seed: Option<u64>,
    /// Who plays; `None` takes the profile of this machine, which only a run with a window makes.
    pub person: Option<PersonId>,
    pub input_recording: InputRecording,
    pub game_quit: GameQuit,
    /// Whether a tuning file with a mistake only keeps its defaults: it can be corrected while the game runs.
    pub starts_with_broken_tuning: bool,
}

impl Default for RuntimeConfig {
    fn default() -> Self {
        Self {
            platform: PlatformConfig::default(),
            files: FileSystemConfig::default(),
            asset_manifests: vec![
                "cooked/asset_manifest.json".to_owned(),
                "game://cooked/asset_manifest.json".to_owned(),
            ],
            scene: None,
            tick_hz: DEFAULT_TICK_HZ,
            max_ticks_per_frame: FixedStepper::MAX_TICKS_PER_FRAME,
            headless_clock: HeadlessClock::default(),
            random_seed: Some(DEFAULT_RANDOM_SEED),
            person: None,
            input_recording: InputRecording::default(),
            game_quit: GameQuit::default(),
            starts_with_broken_tuning: true,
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
