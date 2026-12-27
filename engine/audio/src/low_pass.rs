use std::f64::consts::{FRAC_1_SQRT_2, TAU};

use plana_core::AUDIO_SAMPLE_RATE_HZ;

use crate::{CHANNELS, Frame};

const SAMPLE_RATE_HZ: f64 = AUDIO_SAMPLE_RATE_HZ as f64;

/// A Butterworth filter of the second order, 12 dB per octave.
pub struct LowPass {
    cutoff_hz: f64,
    input: [f32; 3],
    feedback: [f32; 2],
    delayed: [[f32; 2]; CHANNELS],
}

impl LowPass {
    pub fn new(cutoff_hz: f32) -> Self {
        let mut filter = Self {
            cutoff_hz: 0.0,
            input: [0.0; 3],
            feedback: [0.0; 2],
            delayed: [[0.0; 2]; CHANNELS],
        };
        filter.set_cutoff(cutoff_hz);
        filter
    }

    pub fn cutoff_hz(&self) -> f32 {
        self.cutoff_hz as f32
    }

    pub fn set_cutoff(&mut self, cutoff_hz: f32) {
        self.cutoff_hz = f64::from(cutoff_hz).min(0.45 * SAMPLE_RATE_HZ);
        let (sin, cos) = (TAU * self.cutoff_hz / SAMPLE_RATE_HZ).sin_cos();
        let alpha = sin / (2.0 * FRAC_1_SQRT_2);
        let scale = 1.0 + alpha;
        let side = ((1.0 - cos) / 2.0 / scale) as f32;
        self.input = [side, ((1.0 - cos) / scale) as f32, side];
        self.feedback = [(-2.0 * cos / scale) as f32, ((1.0 - alpha) / scale) as f32];
    }

    pub fn process(&mut self, frames: &mut [Frame]) {
        let [b0, b1, b2] = self.input;
        let [a1, a2] = self.feedback;
        for frame in frames {
            for (sample, [first, second]) in frame.iter_mut().zip(&mut self.delayed) {
                let heard = b0 * *sample + *first;
                *first = b1 * *sample - a1 * heard + *second;
                *second = b2 * *sample - a2 * heard;
                *sample = heard;
            }
        }
    }
}
