use std::f64::consts::TAU;

use plana_core::AUDIO_SAMPLE_RATE_HZ;
use plana_core::json::Json;
use plana_core::json_object;

use crate::Frame;

/// Levels are decibels relative to full scale: 0 is the loudest a sample can be, this and below is silence.
pub const SILENCE_DB: f64 = -60.0;

const SAMPLE_RATE_HZ: f64 = AUDIO_SAMPLE_RATE_HZ as f64;
const FLOOR_DB: f64 = -120.0;
const LEVEL_STEP_FRAMES: usize = AUDIO_SAMPLE_RATE_HZ as usize / 4;
const LOW_LIMIT_HZ: f64 = 250.0;
const HIGH_LIMIT_HZ: f64 = 4000.0;

#[derive(Clone, Debug)]
pub struct SoundLevel {
    pub start_sec: f64,
    pub rms_db: f64,
    /// -1 is all left, 1 all right.
    pub balance: f64,
}

/// What a stretch of sound is like, in numbers, for someone who cannot listen to it.
#[derive(Clone, Debug)]
pub struct SoundSummary {
    pub peak_db: f64,
    pub rms_db: f64,
    pub balance: f64,
    /// Samples past full scale: they are cut off, which is heard as crackling.
    pub clipped_samples: u64,
    pub silent_sec: f64,
    /// How much of the energy lies below 250 Hz, between, and above 4 kHz; they add up to 1 unless all is silent.
    pub low_share: f64,
    pub middle_share: f64,
    pub high_share: f64,
    pub levels: Vec<SoundLevel>,
}

fn decibels(amplitude: f64) -> f64 {
    if amplitude > 0.0 {
        (20.0 * amplitude.log10()).max(FLOOR_DB)
    } else {
        FLOOR_DB
    }
}

/// The energy of the left and the right side over a number of frames.
#[derive(Default)]
struct Energy {
    sides: [f64; 2],
    frame_count: usize,
}

impl Energy {
    fn of(frames: &[Frame]) -> Self {
        let mut sides = [0.0; 2];
        for frame in frames {
            for (side, sample) in sides.iter_mut().zip(frame) {
                *side += f64::from(*sample).powi(2);
            }
        }
        Self {
            sides,
            frame_count: frames.len(),
        }
    }

    fn total(&self) -> f64 {
        self.sides[0] + self.sides[1]
    }
    fn rms_db(&self) -> f64 {
        decibels((self.total() / (2 * self.frame_count.max(1)) as f64).sqrt())
    }
    fn balance(&self) -> f64 {
        if self.total() > 0.0 {
            (self.sides[1] - self.sides[0]) / self.total()
        } else {
            0.0
        }
    }
}

/// Two one-pole low passes in a row, 12 dB per octave.
struct BandLimit {
    blend: f64,
    first: f64,
    second: f64,
}

impl BandLimit {
    fn new(cutoff_hz: f64) -> Self {
        Self {
            blend: 1.0 - (-TAU * cutoff_hz / SAMPLE_RATE_HZ).exp(),
            first: 0.0,
            second: 0.0,
        }
    }

    fn filter(&mut self, sample: f64) -> f64 {
        self.first += self.blend * (sample - self.first);
        self.second += self.blend * (self.first - self.second);
        self.second
    }
}

/// The shares of the energy in the low, the middle and the high sounds.
fn measure_bands(frames: &[Frame]) -> [f64; 3] {
    let mut below_low = BandLimit::new(LOW_LIMIT_HZ);
    let mut below_high = BandLimit::new(HIGH_LIMIT_HZ);
    let mut energies = [0.0; 3];
    for [left, right] in frames {
        let mono = f64::midpoint(f64::from(*left), f64::from(*right));
        let low = below_low.filter(mono);
        let low_and_middle = below_high.filter(mono);
        let parts = [low, low_and_middle - low, mono - low_and_middle];
        for (energy, part) in energies.iter_mut().zip(parts) {
            *energy += part * part;
        }
    }
    let total: f64 = energies.iter().sum();
    if total > 0.0 {
        energies.map(|energy| energy / total)
    } else {
        energies
    }
}

impl SoundSummary {
    pub fn of(frames: &[Frame]) -> Self {
        let mut all = Energy::default();
        let mut silent_frames = 0;
        let mut levels = Vec::new();
        for (index, step) in frames.chunks(LEVEL_STEP_FRAMES).enumerate() {
            let energy = Energy::of(step);
            all.sides[0] += energy.sides[0];
            all.sides[1] += energy.sides[1];
            all.frame_count += step.len();
            let level = SoundLevel {
                start_sec: (index * LEVEL_STEP_FRAMES) as f64 / SAMPLE_RATE_HZ,
                rms_db: energy.rms_db(),
                balance: energy.balance(),
            };
            if level.rms_db <= SILENCE_DB {
                silent_frames += step.len();
            }
            levels.push(level);
        }
        let amplitudes = || frames.as_flattened().iter().map(|sample| sample.abs());
        let [low_share, middle_share, high_share] = measure_bands(frames);
        Self {
            peak_db: decibels(amplitudes().fold(0.0, f32::max).into()),
            rms_db: all.rms_db(),
            balance: all.balance(),
            clipped_samples: amplitudes().filter(|&amplitude| amplitude > 1.0).count() as u64,
            silent_sec: silent_frames as f64 / SAMPLE_RATE_HZ,
            low_share,
            middle_share,
            high_share,
            levels,
        }
    }

    pub fn to_json(&self) -> Json {
        let tenths = |value: f64| (value * 10.0).round() / 10.0;
        let hundredths = |value: f64| (value * 100.0).round() / 100.0;
        let levels: Vec<Json> = self
            .levels
            .iter()
            .map(|level| {
                json_object! {
                    "start_sec": level.start_sec,
                    "rms_db": tenths(level.rms_db),
                    "balance": hundredths(level.balance),
                }
            })
            .collect();
        json_object! {
            "peak_db": tenths(self.peak_db),
            "rms_db": tenths(self.rms_db),
            "balance": hundredths(self.balance),
            "clipped_samples": self.clipped_samples,
            "silent_sec": hundredths(self.silent_sec),
            "low_share": hundredths(self.low_share),
            "middle_share": hundredths(self.middle_share),
            "high_share": hundredths(self.high_share),
            "levels": levels,
        }
    }
}
