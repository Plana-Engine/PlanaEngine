use std::array;

use plana_core::AUDIO_SAMPLE_RATE_HZ;

use crate::{CHANNELS, Frame};

/// Lengths of the delay lines in samples at `TUNING_RATE_HZ`.
const COMB_TUNING: [usize; 4] = [1116, 1188, 1277, 1356];
const ALL_PASS_TUNING: [usize; 2] = [556, 441];
const CHANNEL_SPREAD: usize = 23;
const TUNING_RATE_HZ: f32 = 44100.0;
const SAMPLE_RATE_HZ: f32 = AUDIO_SAMPLE_RATE_HZ as f32;
const DAMPING: f32 = 0.3;
const ALL_PASS_FEEDBACK: f32 = 0.5;
const INPUT_GAIN: f32 = 0.03;

struct DelayLine {
    samples: Vec<f32>,
    at: usize,
}

impl DelayLine {
    fn new(tuning: usize) -> Self {
        let length = (tuning as f32 * SAMPLE_RATE_HZ / TUNING_RATE_HZ).round() as usize;
        Self {
            samples: vec![0.0; length],
            at: 0,
        }
    }

    /// Gives the oldest sample and puts what `next` makes of it in its place.
    fn step(&mut self, next: impl FnOnce(f32) -> f32) -> f32 {
        let oldest = self.samples[self.at];
        self.samples[self.at] = next(oldest);
        self.at += 1;
        if self.at == self.samples.len() {
            self.at = 0;
        }
        oldest
    }
}

struct Comb {
    delay: DelayLine,
    feedback: f32,
    filtered: f32,
}

struct Channel {
    combs: [Comb; COMB_TUNING.len()],
    all_passes: [DelayLine; ALL_PASS_TUNING.len()],
}

/// The tail that a room adds to the sounds in it.
pub struct Reverb {
    decay_sec: f32,
    wet_gain: f32,
    channels: [Channel; CHANNELS],
}

impl Default for Reverb {
    fn default() -> Self {
        let mut reverb = Self {
            decay_sec: 0.0,
            wet_gain: 0.0,
            channels: array::from_fn(|channel| {
                let spread = channel * CHANNEL_SPREAD;
                Channel {
                    combs: COMB_TUNING.map(|tuning| Comb {
                        delay: DelayLine::new(tuning + spread),
                        feedback: 0.0,
                        filtered: 0.0,
                    }),
                    all_passes: ALL_PASS_TUNING.map(|tuning| DelayLine::new(tuning + spread)),
                }
            }),
        };
        reverb.set(1.0, 0.0);
        reverb
    }
}

impl Reverb {
    pub fn decay_sec(&self) -> f32 {
        self.decay_sec
    }
    pub fn wet_gain(&self) -> f32 {
        self.wet_gain
    }

    pub fn set(&mut self, decay_sec: f32, wet_gain: f32) {
        self.decay_sec = decay_sec.max(0.05);
        self.wet_gain = wet_gain.max(0.0);
        for comb in self
            .channels
            .iter_mut()
            .flat_map(|channel| &mut channel.combs)
        {
            let loop_sec = comb.delay.samples.len() as f32 / SAMPLE_RATE_HZ;
            comb.feedback = 10.0_f32.powf(-3.0 * loop_sec / self.decay_sec);
        }
    }

    pub fn process(&mut self, frames: &mut [Frame]) {
        for frame in frames {
            for (sample, channel) in frame.iter_mut().zip(&mut self.channels) {
                *sample += self.wet_gain * channel.tail(*sample);
            }
        }
    }
}

impl Channel {
    fn tail(&mut self, dry: f32) -> f32 {
        let mut tail = 0.0;
        for comb in &mut self.combs {
            tail += comb.delay.step(|delayed| {
                comb.filtered = delayed * (1.0 - DAMPING) + comb.filtered * DAMPING;
                dry * INPUT_GAIN + comb.filtered * comb.feedback
            });
        }
        for all_pass in &mut self.all_passes {
            tail = all_pass.step(|delayed| tail + delayed * ALL_PASS_FEEDBACK) - tail;
        }
        tail
    }
}
