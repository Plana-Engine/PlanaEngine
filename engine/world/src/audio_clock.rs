use crate::Resource;
use crate::components::RuntimeKey;
use plana_core::AUDIO_SAMPLE_RATE_HZ;

#[derive(Clone, Copy, Debug, Resource)]
#[resource(key = RuntimeKey)]
pub struct AudioClock {
    pub frames: u64,
    pub sample_rate_hz: u32,
    /// The part of a frame that the ticks so far left over.
    pub carried_fraction: f64,
}

impl Default for AudioClock {
    fn default() -> Self {
        Self {
            frames: 0,
            sample_rate_hz: AUDIO_SAMPLE_RATE_HZ,
            carried_fraction: 0.0,
        }
    }
}

impl AudioClock {
    pub fn time_sec(&self) -> f64 {
        if self.sample_rate_hz == 0 {
            0.0
        } else {
            self.frames as f64 / f64::from(self.sample_rate_hz)
        }
    }

    /// How many whole frames the next tick plays.
    pub fn take_tick_frames(&mut self, tick_sec: f64) -> u64 {
        let exact = tick_sec.max(0.0) * f64::from(self.sample_rate_hz) + self.carried_fraction;
        let nearest = exact.round();
        let whole = if (exact - nearest).abs() < 1.0e-6 {
            nearest
        } else {
            exact.floor()
        };
        self.carried_fraction = (exact - whole).max(0.0);
        whole as u64
    }
}
