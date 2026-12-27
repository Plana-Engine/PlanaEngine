use std::io::Cursor;
use std::sync::Arc;

use hound::{SampleFormat, WavSpec, WavWriter};
use plana_audio::{AudioEngine, Frame, Sound, SoundCategory, StreamHandle};
use plana_core::AUDIO_SAMPLE_RATE_HZ;

/// One tick at 60 Hz.
pub const TICK_FRAMES: u32 = 800;
pub const SAMPLE_RATE_HZ: f64 = AUDIO_SAMPLE_RATE_HZ as f64;

/// A WAV file of 32-bit floats, which keeps every sample as it is.
pub fn wav(samples: &[f32], channels: u16, sample_rate: u32) -> Vec<u8> {
    let spec = WavSpec {
        channels,
        sample_rate,
        bits_per_sample: 32,
        sample_format: SampleFormat::Float,
    };
    let mut bytes = Cursor::new(Vec::new());
    let mut writer = WavWriter::new(&mut bytes, spec).unwrap();
    for &sample in samples {
        writer.write_sample(sample).unwrap();
    }
    writer.finalize().unwrap();
    bytes.into_inner()
}

pub fn sound(frames: &[Frame]) -> Arc<Sound> {
    let bytes = wav(frames.as_flattened(), 2, AUDIO_SAMPLE_RATE_HZ);
    Arc::new(Sound::parse(bytes).unwrap())
}

pub fn open(engine: &mut AudioEngine, frames: &[Frame]) -> StreamHandle {
    engine
        .open_stream(&sound(frames), SoundCategory::Effects, "signal")
        .unwrap()
}

/// Different on each side, and louder towards its end, so that every stretch of it can be told from the others.
pub fn signal(frame_count: u32) -> Vec<Frame> {
    let tone = |hz: f64, frame: u32| {
        let ramp = 0.25 + 0.5 * f64::from(frame) / f64::from(frame_count);
        (ramp * (std::f64::consts::TAU * hz * f64::from(frame) / SAMPLE_RATE_HZ).sin()) as f32
    };
    (0..frame_count)
        .map(|frame| [tone(440.0, frame), tone(3000.0, frame)])
        .collect()
}

pub fn mix_ticks(engine: &mut AudioEngine, ticks: u32) -> Vec<Frame> {
    (0..ticks)
        .flat_map(|_| engine.mix(TICK_FRAMES).to_vec())
        .collect()
}

pub fn largest_difference(a: &[Frame], b: &[Frame]) -> f32 {
    assert_eq!(a.len(), b.len());
    let pairs = a.as_flattened().iter().zip(b.as_flattened());
    pairs.fold(0.0, |largest, (a, b)| largest.max((a - b).abs()))
}

pub fn is_silent(frames: &[Frame]) -> bool {
    frames.iter().all(|frame| *frame == [0.0; 2])
}
