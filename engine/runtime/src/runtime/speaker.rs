//! The speakers of a game with a window, and the ticks that keep up with them.

use log::info;
use plana_audio::{AudioDevice, Frame, Pacer, target_buffered_frames};
use plana_core::AUDIO_SAMPLE_RATE_HZ;
use plana_core::error::Result;
use plana_platform::speaker::Speaker;

use super::Runtime;
use crate::sounds::Audio;

const MOST_BUFFERED_FRAMES: u32 = AUDIO_SAMPLE_RATE_HZ / 5;

struct SpeakerDevice(Speaker);

impl AudioDevice for SpeakerDevice {
    fn queued_frames(&self) -> u64 {
        self.0.queued_frames()
    }
    fn queue(&mut self, frames: &[Frame]) -> Result<()> {
        self.0.queue(frames)
    }
    fn is_headphones(&self) -> bool {
        self.0.is_headphones()
    }
}

impl Runtime {
    pub(super) fn open_speaker(&mut self) -> Result<()> {
        let prefill = target_buffered_frames(self.config.tick_sec());
        if self.config.has_window()
            && let Some(audio) = self.world.service_mut::<Audio>()
            && !audio.engine.has_output()
        {
            let speaker = Box::new(SpeakerDevice(Speaker::open()?));
            audio
                .engine
                .start_output(speaker, MOST_BUFFERED_FRAMES, prefill)?;
            info!("Audio output: started");
        }
        Ok(())
    }

    /// Without a word when there is still none, as a window gets the focus often.
    pub(super) fn open_speaker_again(&mut self) {
        _ = self.open_speaker();
    }

    /// What the time of a frame is multiplied with so that the speakers neither run out of sound nor fall behind.
    pub(super) fn speaker_pace(&self) -> f64 {
        let audio = self.world.service::<Audio>();
        let buffered = audio.and_then(|audio| audio.engine.buffered_output_frames());
        let tick_sec = self.config.tick_sec();
        let pacer = Pacer {
            target_buffered_frames: target_buffered_frames(tick_sec),
            dead_zone_frames: (tick_sec * f64::from(AUDIO_SAMPLE_RATE_HZ)) as u32,
        };
        buffered.map_or(1.0, |buffered| pacer.scale(buffered))
    }
}
