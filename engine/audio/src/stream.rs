use std::sync::Arc;

use plana_core::error::Result;
use plana_core::math::Vec3;

use crate::Frame;
use crate::cue::SoundCategory;
use crate::headphones::HeadphoneFilters;
use crate::low_pass::LowPass;
use crate::panner::SpatialPanner;
use crate::sound::{Sound, SoundReader};
use crate::spatial::SpatialMix;

/// How long the mixer takes to follow a changed volume or direction, so that a step between ticks does not click.
pub const SMOOTHING_FRAMES: u32 = 480;
/// How long the filters go on after the last frame of the sound, so that its end is not cut off.
const TAIL_FRAMES: usize = 4800;

#[derive(Clone, Copy, PartialEq, Eq)]
pub enum Playback {
    Paused,
    Playing { from_clock_frame: u64 },
    AtEnd,
}

/// One play of a sound.
pub struct Stream {
    pub name: String,
    pub category: SoundCategory,
    pub sound: Arc<Sound>,
    pub mix: SpatialMix,
    pub playback: Playback,
    pub is_looping: bool,
    pub to_effects: bool,
    pub low_pass: Option<LowPass>,
    reader: SoundReader,
    tail_frames_left: usize,
    /// `None` until something was heard: the first volume counts at once.
    volume: Option<SmoothVolume>,
    /// Made for the first direction.
    panner: Option<Box<SpatialPanner>>,
}

/// Goes in a line to each new volume.
struct SmoothVolume {
    from: f32,
    to: f32,
    frames_done: u32,
}

impl SmoothVolume {
    fn current(&self) -> f32 {
        if self.frames_done >= SMOOTHING_FRAMES {
            return self.to;
        }
        let blend = self.frames_done as f32 / SMOOTHING_FRAMES as f32;
        self.from + (self.to - self.from) * blend
    }

    fn apply(&mut self, frames: &mut [Frame]) {
        for frame in frames {
            let gain = self.current();
            *frame = frame.map(|sample| sample * gain);
            self.frames_done = (self.frames_done + 1).min(SMOOTHING_FRAMES);
        }
    }
}

impl Stream {
    pub fn new(name: &str, category: SoundCategory, sound: &Arc<Sound>) -> Result<Self> {
        Ok(Self {
            name: name.to_owned(),
            category,
            reader: SoundReader::new(sound)?,
            sound: sound.clone(),
            mix: SpatialMix::default(),
            playback: Playback::Paused,
            is_looping: false,
            to_effects: false,
            low_pass: None,
            tail_frames_left: 0,
            volume: None,
            panner: None,
        })
    }

    pub fn cursor(&self) -> u64 {
        self.reader.cursor()
    }

    pub fn seek(&mut self, frame: u64) {
        if let Err(error) = self.reader.seek(&self.sound, frame) {
            log::error!("cannot seek an audio stream: {error}");
        }
    }

    /// A gain that is not finite is silence: it would stay in the reverb for ever.
    pub fn set_mix(&mut self, mut mix: SpatialMix) {
        if !mix.gain.is_finite() {
            mix.gain = 0.0;
        }
        self.mix = mix;
        if self.panner.is_none() && mix.direction != Vec3::ZERO {
            self.panner = Some(Box::default());
        }
        if let Some(panner) = &mut self.panner {
            panner.set_direction(mix.direction);
        }
    }

    /// Puts what is heard from `clock_frame` on in `out`, which is silent, and says whether anything is.
    pub fn render(
        &mut self,
        clock_frame: u64,
        category_gain: f32,
        headphones: Option<&HeadphoneFilters>,
        out: &mut [Frame],
    ) -> bool {
        let count = self.read_from(clock_frame, category_gain, out);
        if count > 0 {
            self.tail_frames_left = TAIL_FRAMES;
        } else if self.tail_frames_left == 0 {
            return false;
        } else {
            self.tail_frames_left = self.tail_frames_left.saturating_sub(out.len());
        }
        if let Some(low_pass) = &mut self.low_pass {
            low_pass.process(out);
        }
        if let Some(panner) = &mut self.panner {
            panner.process(out, headphones);
        }
        true
    }

    /// The sound at its volume; gives how many frames of it there were.
    fn read_from(&mut self, clock_frame: u64, category_gain: f32, out: &mut [Frame]) -> usize {
        let Playback::Playing { from_clock_frame } = self.playback else {
            return 0;
        };
        let wait = from_clock_frame.saturating_sub(clock_frame);
        if wait >= out.len() as u64 {
            return 0;
        }
        let out = &mut out[wait as usize..];
        let count = self.read(out);
        if count < out.len() {
            self.playback = Playback::AtEnd;
        }
        let gain = self.mix.gain * category_gain;
        let volume = self.volume.get_or_insert(SmoothVolume {
            from: gain,
            to: gain,
            frames_done: 0,
        });
        if gain != volume.to {
            *volume = SmoothVolume {
                from: volume.current(),
                to: gain,
                frames_done: 0,
            };
        }
        volume.apply(&mut out[..count]);
        count
    }

    fn read(&mut self, out: &mut [Frame]) -> usize {
        let mut count = self.reader.read(&self.sound, out);
        while self.is_looping && count < out.len() {
            self.seek(0);
            let more = self.reader.read(&self.sound, &mut out[count..]);
            if more == 0 {
                break;
            }
            count += more;
        }
        count
    }
}
