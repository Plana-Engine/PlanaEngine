use crate::Reflect;

/// A game countdown a system advances with the tick's time; a loaded save starts it from 0 again
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct GameTimer {
    #[field(default = 1.0, at_least = 0.001)]
    pub duration_sec: f32,
    pub repeating: bool,
    #[field(transient, read_only, at_least = 0.0)]
    pub elapsed_sec: f32,
}

impl GameTimer {
    pub fn once(duration_sec: f32) -> Self {
        Self {
            duration_sec,
            ..Self::default()
        }
    }
    pub fn repeating(duration_sec: f32) -> Self {
        Self {
            duration_sec,
            repeating: true,
            ..Self::default()
        }
    }

    /// Whether this tick reached the end.
    #[must_use]
    pub fn tick(&mut self, delta_sec: f32) -> bool {
        if self.is_finished() {
            return false;
        }
        self.elapsed_sec += delta_sec;
        if self.elapsed_sec < self.duration_sec {
            return false;
        }
        let keeps_rest = self.repeating && self.duration_sec > 0.0;
        self.elapsed_sec = if keeps_rest {
            self.elapsed_sec - self.duration_sec
        } else {
            self.duration_sec
        };
        true
    }
    pub fn is_finished(&self) -> bool {
        !self.repeating && self.elapsed_sec >= self.duration_sec
    }
    pub fn reset(&mut self) {
        self.elapsed_sec = 0.0;
    }
}
