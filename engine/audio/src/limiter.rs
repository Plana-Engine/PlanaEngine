use plana_core::AUDIO_SAMPLE_RATE_HZ;

use crate::Frame;

const RECOVERY_SEC: f32 = 0.1;
const RECOVERY_PER_FRAME: f32 = 1.0 / (RECOVERY_SEC * AUDIO_SAMPLE_RATE_HZ as f32);
const INAUDIBLE_STEP: f32 = 1.0e-3;

fn peak(frame: Frame) -> f32 {
    frame[0].abs().max(frame[1].abs())
}

/// Turns the whole mix down while many sounds together are louder than a speaker can play, instead of cutting the tops
/// off the wave. A mix that fits passes unchanged.
pub struct MixLimiter {
    gain: f32,
}

impl Default for MixLimiter {
    fn default() -> Self {
        Self { gain: 1.0 }
    }
}

impl MixLimiter {
    pub fn apply(&mut self, frames: &mut [Frame]) {
        if self.gain == 1.0 && frames.iter().all(|&frame| peak(frame) <= 1.0) {
            return;
        }
        for frame in frames {
            self.gain += (1.0 - self.gain) * RECOVERY_PER_FRAME;
            if self.gain > 1.0 - INAUDIBLE_STEP {
                self.gain = 1.0;
            }
            let peak = peak(*frame);
            if peak * self.gain > 1.0 {
                self.gain = 1.0 / peak;
            }
            *frame = frame.map(|sample| sample * self.gain);
        }
    }
}
