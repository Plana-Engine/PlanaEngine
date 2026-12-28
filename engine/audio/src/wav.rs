use std::io::Cursor;

use hound::{SampleFormat, WavSpec, WavWriter};
use plana_core::AUDIO_SAMPLE_RATE_HZ;
use plana_core::error::{Error, ErrorCode, Result};

use crate::{CHANNELS, Frame};

pub fn encode_wav_pcm16(frames: &[Frame]) -> Result<Vec<u8>> {
    const HEADER_BYTES: u64 = 44;
    let file_bytes = HEADER_BYTES + frames.len() as u64 * 4;
    if file_bytes > u64::from(u32::MAX) {
        return Err(Error::new(
            ErrorCode::Unsupported,
            format!("WAV: {file_bytes} bytes of audio is over 4 GB"),
        ));
    }
    encode(frames).map_err(|error| Error::new(ErrorCode::Unsupported, format!("WAV: {error}")))
}

fn encode(frames: &[Frame]) -> hound::Result<Vec<u8>> {
    let spec = WavSpec {
        channels: CHANNELS as u16,
        sample_rate: AUDIO_SAMPLE_RATE_HZ,
        bits_per_sample: 16,
        sample_format: SampleFormat::Int,
    };
    let mut bytes = Cursor::new(Vec::new());
    let mut writer = WavWriter::new(&mut bytes, spec)?;
    for sample in frames.as_flattened() {
        writer.write_sample((sample.clamp(-1.0, 1.0) * f32::from(i16::MAX)).round() as i16)?;
    }
    writer.finalize()?;
    Ok(bytes.into_inner())
}
