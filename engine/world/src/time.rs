use crate::Resource;
use crate::components::RuntimeKey;

pub const DEFAULT_FIXED_TICK_HZ: u32 = 60;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum TimePause {
    #[default]
    None,
    /// `delta_sec` is 0, but real time goes on at `speed`: the UI and its sounds play.
    ByGame,
    ByTools,
    /// The simulation is paused, and `delta_sec` and `speed` are those of the cutscene that plays as a preview: only
    /// what a cutscene moves (its clock, sound and animation) follows them.
    SequencePreview,
}

/// How far the game has played. The world holds it, so a snapshot goes back to it like to the rest of the game.
#[derive(Clone, Debug, Default, Resource)]
#[resource(key = RuntimeKey)]
pub struct PlayedTime {
    /// Since the play began. It stands in a pause and goes slower in slow motion.
    pub game_sec: f64,
    /// Ticks of this scene in which game time passed.
    pub scene_ticks: u32,
    /// Time has passed in this scene, if only in a pause of the game.
    pub scene_started: bool,
}

#[derive(Clone, Debug, Resource)]
#[resource(key = RuntimeKey)]
pub struct FixedTime {
    /// Counts on in a pause: what moves with the game follows `game_sec`.
    pub tick: u64,
    /// The game time that had passed when the tick began.
    pub game_sec: f64,
    pub step_sec: f64,
    pub delta_sec: f32,
    pub speed: f64,
    pub real_time: bool,
    pub deterministic: bool,
    pub pause: TimePause,
    /// The game has run in this scene, or a tool held it only later.
    pub scene_started: bool,
}

impl Default for FixedTime {
    fn default() -> Self {
        let step_sec = 1.0 / f64::from(DEFAULT_FIXED_TICK_HZ);
        Self {
            tick: 0,
            game_sec: 0.0,
            step_sec,
            delta_sec: step_sec as f32,
            speed: 1.0,
            real_time: true,
            deterministic: false,
            pause: TimePause::None,
            scene_started: false,
        }
    }
}

impl FixedTime {
    pub fn is_paused(&self) -> bool {
        self.pause != TimePause::None
    }
    pub fn is_paused_by_game(&self) -> bool {
        self.pause == TimePause::ByGame
    }
    pub fn is_paused_by_tools(&self) -> bool {
        self.is_paused() && !self.is_paused_by_game()
    }
    /// The game time that passes in the tick.
    pub fn game_delta_sec(&self) -> f64 {
        if self.is_paused() {
            0.0
        } else {
            self.delta_sec.into()
        }
    }
    /// Until time first moves, a system shows the authored start values and goes on reading them: a person still edits.
    pub fn has_time_moved(&self) -> bool {
        self.scene_started || self.delta_sec > 0.0
    }
}

/// Where the frame that is drawn stands between two ticks.
#[derive(Clone, Copy, Debug, Resource)]
#[resource(key = RuntimeKey)]
pub struct FrameTime {
    /// Of the picture that shows it: frames that are not drawn have the number of the next one that is.
    pub frame: u64,
    pub delta_sec: f64,
    pub game_delta_sec: f64,
    /// 0 shows the tick before the latest one, 1 the latest.
    pub interpolation_alpha: f64,
    pub latest_tick: u64,
    pub scene_started: bool,
}

impl Default for FrameTime {
    fn default() -> Self {
        Self {
            frame: 0,
            delta_sec: 0.0,
            game_delta_sec: 0.0,
            interpolation_alpha: 1.0,
            latest_tick: 0,
            scene_started: false,
        }
    }
}

impl FrameTime {
    /// Otherwise the frame shows the latest tick itself.
    pub fn is_between_ticks(&self) -> bool {
        self.interpolation_alpha < 1.0 && self.latest_tick != 0
    }
}
