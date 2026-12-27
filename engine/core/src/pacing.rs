//! From the time each frame took to the ticks it runs.

pub const DEFAULT_TICK_HZ: u32 = 60;
pub const DEFAULT_TICK_SEC: f64 = 1.0 / DEFAULT_TICK_HZ as f64;

/// Evens out the measured frame times, so that motion stays smooth when vsync blocks in bursts. In the long run it
/// gives as much time as was measured.
#[derive(Clone, Debug)]
pub struct FramePacer {
    tick_sec: f64,
    average_sec: f64,
    averaged_frames: u32,
    owed_sec: f64,
    smoothed_owed_sec: f64,
}

const AVERAGE_WEIGHT: f64 = 0.05;
const OWED_TIME_WEIGHT: f64 = 0.05;
const HITCH_TICKS: f64 = 4.0;

impl FramePacer {
    pub fn new(tick_sec: f64) -> Self {
        assert!(tick_sec > 0.0, "a tick of {tick_sec} s");
        Self {
            tick_sec,
            average_sec: 0.0,
            averaged_frames: 0,
            owed_sec: 0.0,
            smoothed_owed_sec: 0.0,
        }
    }

    /// The time to advance by for a frame that took `measured_sec`.
    pub fn advance(&mut self, measured_sec: f64) -> f64 {
        let measured = measured_sec.max(0.0);
        self.owed_sec += measured;
        if measured > self.tick_sec * HITCH_TICKS
            || self.owed_sec > self.tick_sec * (HITCH_TICKS + 1.0)
        {
            self.smoothed_owed_sec = 0.0;
            return std::mem::take(&mut self.owed_sec).max(0.0);
        }
        self.averaged_frames = (self.averaged_frames + 1).min(1000);
        let weight = AVERAGE_WEIGHT.max(1.0 / f64::from(self.averaged_frames));
        self.average_sec += (measured - self.average_sec) * weight;

        let advanced = (self.average_sec + self.smoothed_owed_sec * OWED_TIME_WEIGHT).max(0.0);
        self.owed_sec -= advanced;
        self.smoothed_owed_sec += (self.owed_sec - self.smoothed_owed_sec) * OWED_TIME_WEIGHT;
        advanced
    }
}

#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct FixedSteps {
    pub ticks: u32,
    /// How far the frame is between the last tick (0) and the next one (1).
    pub alpha: f64,
    /// Time given up because the frame would have needed too many ticks.
    pub dropped_sec: f64,
}

#[derive(Clone, Debug)]
pub struct FixedStepper {
    step_sec: f64,
    max_ticks_per_frame: u32,
    accumulated_sec: f64,
    total_ticks: u64,
}

impl FixedStepper {
    pub const MAX_TICKS_PER_FRAME: u32 = 8;

    pub fn new(step_sec: f64, max_ticks_per_frame: u32) -> Self {
        assert!(
            step_sec > 0.0 && max_ticks_per_frame > 0,
            "{max_ticks_per_frame} ticks of {step_sec} s"
        );
        Self {
            step_sec,
            max_ticks_per_frame,
            accumulated_sec: 0.0,
            total_ticks: 0,
        }
    }
    pub fn reset(&mut self) {
        self.accumulated_sec = 0.0;
        self.total_ticks = 0;
    }
    pub fn total_ticks(&self) -> u64 {
        self.total_ticks
    }

    pub fn advance(&mut self, frame_sec: f64) -> FixedSteps {
        self.accumulated_sec += frame_sec.max(0.0);
        let most = self.step_sec * f64::from(self.max_ticks_per_frame);
        let dropped_sec = (self.accumulated_sec - most).max(0.0);
        self.accumulated_sec = self.accumulated_sec.min(most);
        let mut ticks = 0;
        while self.accumulated_sec + 1e-12 >= self.step_sec && ticks < self.max_ticks_per_frame {
            self.accumulated_sec = (self.accumulated_sec - self.step_sec).max(0.0);
            ticks += 1;
        }
        self.total_ticks += u64::from(ticks);
        FixedSteps {
            ticks,
            alpha: (self.accumulated_sec / self.step_sec).clamp(0.0, 1.0),
            dropped_sec,
        }
    }
}
