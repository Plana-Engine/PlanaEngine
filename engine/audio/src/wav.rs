use std::io::Cursor;
use std::path::Path;

use hound::{SampleFormat, WavSpec, WavWriter};
use plana_core::AUDIO_SAMPLE_RATE_HZ;
use plana_core::error::{Error, ErrorCode, Result};
use plana_platform::disk::write_file_atomic;

use crate::{CHANNELS, Frame};

pub fn write_wav_pcm16(path: &Path, frames: &[Frame]) -> Result<()> {
    const HEADER_BYTES: u64 = 44;
    let file_bytes = HEADER_BYTES + frames.len() as u64 * 4;
    if file_bytes > u64::from(u32::MAX) {
        return Err(Error::new(
            ErrorCode::Unsupported,
            format!("WAV: {file_bytes} bytes of audio is over 4 GB"),
        ));
    }
    let bytes = encode(frames)
        .map_err(|error| Error::new(ErrorCode::Unsupported, format!("WAV: {error}")))?;
    write_file_atomic(path, &bytes)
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
