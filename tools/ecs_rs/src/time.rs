use crate::components::RuntimeKey;
use crate::resource;

pub const DEFAULT_FIXED_TICK_HZ: u32 = 60;

#[derive(Clone, Debug)]
pub struct FixedTime {
    pub tick: u64,
    pub step_sec: f64,
    pub delta_sec: f32,
    pub speed: f64,
    pub real_time: bool,
    pub deterministic: bool,
    /// `delta_sec` is 0, but real time goes on at `speed`: the UI and its sounds play.
    pub paused_by_game: bool,
    /// The simulation is paused, and `delta_sec` and `speed` are those of the cutscene that plays as a preview: only
    /// what a cutscene moves (its clock, sound and animation) follows them.
    pub previews_sequence: bool,
}
resource!(FixedTime, "FixedTime", key = RuntimeKey);

impl Default for FixedTime {
    fn default() -> Self {
        let step_sec = 1.0 / f64::from(DEFAULT_FIXED_TICK_HZ);
        #[allow(clippy::cast_possible_truncation)]
        let delta_sec = step_sec as f32;
        Self {
            tick: 0,
            step_sec,
            delta_sec,
            speed: 1.0,
            real_time: true,
            deterministic: false,
            paused_by_game: false,
            previews_sequence: false,
        }
    }
}

impl FixedTime {
    pub fn is_paused(&self) -> bool {
        self.previews_sequence || !(self.delta_sec > 0.0)
    }
    pub fn is_paused_by_tools(&self) -> bool {
        self.is_paused() && !self.paused_by_game
    }
}
