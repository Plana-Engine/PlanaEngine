//! What a sound file becomes before it is encoded.

use std::f32::consts::FRAC_1_SQRT_2;
use std::f64::consts::TAU;

use plana_cooker::audio::{DecodedAudio, decode_audio};

/// A WAV file of 32-bit float samples.
fn wav(channels: u16, sample_rate_hz: u32, samples: &[f32]) -> Vec<u8> {
    const FLOAT: u16 = 3;
    let data = bytemuck::cast_slice::<f32, u8>(samples);
    let frame_bytes = channels * 4;
    [
        &b"RIFF"[..],
        &(36 + data.len() as u32).to_le_bytes(),
        b"WAVEfmt ",
        &16_u32.to_le_bytes(),
        &FLOAT.to_le_bytes(),
        &channels.to_le_bytes(),
        &sample_rate_hz.to_le_bytes(),
        &(sample_rate_hz * u32::from(frame_bytes)).to_le_bytes(),
        &frame_bytes.to_le_bytes(),
        &32_u16.to_le_bytes(),
        b"data",
        &(data.len() as u32).to_le_bytes(),
        data,
    ]
    .concat()
}

/// One second.
fn tone(hz: f64, sample_rate_hz: u32) -> Vec<f32> {
    (0..sample_rate_hz)
        .map(|frame| 0.5 * (TAU * hz * f64::from(frame) / f64::from(sample_rate_hz)).sin() as f32)
        .collect()
}

fn decode(file: &[u8]) -> DecodedAudio {
    decode_audio(file, ".wav").unwrap()
}

/// The root mean square without both ends, where a resampled sound starts and stops.
fn loudness(samples: &[f32]) -> f32 {
    let middle = &samples[4_000..samples.len() - 4_000];
    (middle.iter().map(|sample| sample * sample).sum::<f32>() / middle.len() as f32).sqrt()
}

#[test]
fn a_sound_at_48_khz_keeps_its_samples() {
    let samples = tone(440.0, 48_000);
    assert_eq!(decode(&wav(1, 48_000, &samples)).samples, samples);
}

#[test]
fn a_sound_of_another_sample_rate_keeps_its_length_and_its_tones() {
    for sample_rate_hz in [11_025, 22_050, 32_000, 44_100, 88_200, 96_000] {
        let resampled = decode(&wav(1, sample_rate_hz, &tone(200.0, sample_rate_hz)));
        assert_eq!(resampled.samples.len(), 48_000, "{sample_rate_hz} Hz");
        let error = resampled.samples[4_000..44_000]
            .iter()
            .zip(&tone(200.0, 48_000)[4_000..])
            .fold(0.0_f32, |most, (a, b)| most.max((a - b).abs()));
        assert!(error < 0.03, "{sample_rate_hz} Hz: {error}");
    }
}

#[test]
fn high_tones_stay_and_those_past_the_new_rate_vanish() {
    let high = decode(&wav(1, 44_100, &tone(18_000.0, 44_100)));
    assert!((loudness(&high.samples) - 0.5 * FRAC_1_SQRT_2).abs() < 0.001);
    let too_high = decode(&wav(1, 96_000, &tone(30_000.0, 96_000)));
    assert!(loudness(&too_high.samples) < 0.001);
}

#[test]
fn surround_sound_becomes_stereo() {
    // Front left, front right, center, bass, rear left, rear right
    let only = |channel: usize| {
        let samples: Vec<f32> = (0..6 * 100)
            .map(|sample| f32::from(sample % 6 == channel))
            .collect();
        let mixed = decode(&wav(6, 48_000, &samples));
        assert_eq!((mixed.channels, mixed.samples.len()), (2, 200));
        [mixed.samples[100], mixed.samples[101]]
    };
    let front = 1.0 / (1.0 + 2.0 * FRAC_1_SQRT_2);
    let near = |a: [f32; 2], b: [f32; 2]| (a[0] - b[0]).abs() + (a[1] - b[1]).abs() < 1e-5;
    assert!(near(only(0), [front, 0.0]));
    assert!(near(only(1), [0.0, front]));
    assert!(near(only(2), [front * FRAC_1_SQRT_2; 2]));
    assert!(near(only(3), [0.0; 2]));
    assert!(near(only(4), [front * FRAC_1_SQRT_2, 0.0]));
}

#[test]
fn a_cut_off_file_is_an_error_but_not_one_whose_length_is_unknown() {
    let mut file = wav(1, 48_000, &tone(440.0, 48_000));
    assert!(decode_audio(&file[..file.len() / 2], ".wav").is_err());

    // What a program writes that sends its WAV to a pipe.
    for length_at in [4, 40] {
        file[length_at..length_at + 4].fill(0xFF);
    }
    assert_eq!(decode(&file).samples.len(), 48_000);
}

#[test]
fn a_sample_rate_that_no_sound_has_is_an_error() {
    for sample_rate_hz in [0, 1, u32::MAX] {
        let mut file = wav(1, 48_000, &[0.5; 480]);
        file[24..28].copy_from_slice(&sample_rate_hz.to_le_bytes());
        assert!(decode_audio(&file, ".wav").is_err(), "{sample_rate_hz} Hz");
    }
}

/// Silence in MPEG-1 Layer III, mono, 44.1 kHz.
fn mp3_frames(bit_rate_index: u8, frame_bytes: usize, count: usize) -> Vec<u8> {
    let mut frame = vec![0; frame_bytes];
    frame[..4].copy_from_slice(&[0xFF, 0xFB, bit_rate_index << 4, 0xC4]);
    frame.repeat(count)
}

#[test]
fn a_whole_mp3_without_a_length_is_not_cut_off() {
    let steady = mp3_frames(14, 1044, 220);
    assert!(decode_audio(&steady, ".mp3").is_ok());
    // 32 kbit/s at the quiet start, then 320 kbit/s: 220 whole frames.
    let varying = [mp3_frames(1, 104, 20), mp3_frames(14, 1044, 200)].concat();
    let decoded = decode_audio(&varying, ".mp3");
    let sound = decoded.unwrap_or_else(|error| panic!("{error}"));
    assert_eq!(sound.channels, 1);
    assert!(sound.samples.len() > 200 * 1152);
}
