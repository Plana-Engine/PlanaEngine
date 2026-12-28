//! Sound: files, cues, and a mixer that needs no device. A device only listens to what was mixed.

mod cue;
mod engine;
mod headphones;
mod limiter;
mod low_pass;
mod output;
mod panner;
mod paudio;
mod reverb;
mod sound;
mod spatial;
mod stream;
mod summary;
mod wav;

pub use cue::{SoundCategory, SoundCue, SoundCueLibrary, SoundPriority};
pub use engine::{AudioEngine, StreamHandle};
pub use headphones::{DEFAULT_HEADPHONE_FILTERS, HeadphoneFilters};
pub use output::{AudioDevice, MIN_TARGET_BUFFERED_FRAMES, Pacer, target_buffered_frames};
pub use sound::Sound;
pub use spatial::{SpatialAttenuation, SpatialMix, decibels_to_gain};
pub use summary::{SILENCE_DB, SoundLevel, SoundSummary};
pub use wav::encode_wav_pcm16;

pub const CHANNELS: usize = 2;

/// The left and the right sample of one moment, at `plana_core::AUDIO_SAMPLE_RATE_HZ`.
pub type Frame = [f32; CHANNELS];
