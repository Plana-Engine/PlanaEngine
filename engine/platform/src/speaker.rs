use plana_core::AUDIO_SAMPLE_RATE_HZ;
use plana_core::error::{Error, ErrorCode, Result};
use sdl3::audio::{AudioFormat, AudioSpec, AudioStreamOwner};

use crate::headphones::default_output_is_headphones;
use crate::held::Held;

type Frame = [f32; 2];

/// The default sound device of the computer. It plays what is queued, and silence when there is nothing; when the
/// default changes, the sound moves to the new one.
pub struct Speaker {
    stream: Held<AudioStreamOwner>,
    device_name: Option<String>,
    is_headphones: bool,
}

fn failed(error: sdl3::Error) -> Error {
    Error::new(ErrorCode::IoFailed, error.to_string())
}

impl Speaker {
    /// Only the main thread may call it.
    pub fn open() -> Result<Self> {
        let audio = sdl3::init().and_then(|sdl| sdl.audio()).map_err(failed)?;
        let spec = AudioSpec::new(
            Some(AUDIO_SAMPLE_RATE_HZ as i32),
            Some(size_of::<Frame>() as i32 / size_of::<f32>() as i32),
            Some(AudioFormat::f32_sys()),
        );
        let stream = audio
            .default_playback_device()
            .open_device_stream(Some(&spec))
            .map_err(failed)?;
        stream.resume().map_err(failed)?;
        let mut speaker = Self {
            stream: Held::new(stream),
            device_name: None,
            is_headphones: false,
        };
        speaker.look_at_device();
        Ok(speaker)
    }

    pub fn queue(&mut self, frames: &[Frame]) -> Result<()> {
        self.look_at_device();
        self.stream
            .put_data_f32(frames.as_flattened())
            .map_err(failed)
    }

    /// As far as the computer knows: it calls many headphones speakers.
    pub fn is_headphones(&self) -> bool {
        self.is_headphones
    }

    /// Asks the computer only when the sound has moved to another device.
    fn look_at_device(&mut self) {
        let name = self.stream.device_name();
        if name != self.device_name {
            self.is_headphones = default_output_is_headphones();
            log::info!(
                "Sound plays on '{}' ({})",
                name.as_deref().unwrap_or("no device"),
                if self.is_headphones {
                    "headphones"
                } else {
                    "speakers"
                }
            );
            self.device_name = name;
        }
    }

    pub fn queued_frames(&self) -> u64 {
        let bytes = self.stream.queued_bytes().unwrap_or(0);
        u64::try_from(bytes).unwrap_or(0) / size_of::<Frame>() as u64
    }
}
