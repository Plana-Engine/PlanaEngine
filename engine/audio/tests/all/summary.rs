use std::f64::consts::TAU;

use plana_audio::{AudioEngine, Frame, SILENCE_DB, SoundSummary};

use crate::support::{SAMPLE_RATE_HZ, open};

fn tone(hz: f64, gains: [f64; 2], duration_sec: f64) -> Vec<Frame> {
    (0..(duration_sec * SAMPLE_RATE_HZ) as u32)
        .map(|frame| {
            let wave = (TAU * hz * f64::from(frame) / SAMPLE_RATE_HZ).sin();
            gains.map(|gain| (wave * gain) as f32)
        })
        .collect()
}

#[test]
fn tells_how_loud_a_tone_is_and_which_side_it_comes_from() {
    let both = SoundSummary::of(&tone(1000.0, [1.0, 1.0], 1.0));
    assert!(both.peak_db.abs() < 0.01);
    assert!((both.rms_db + 3.01).abs() < 0.02);
    assert!(both.balance.abs() < 1.0e-6);
    assert_eq!((both.silent_sec, both.clipped_samples), (0.0, 0));
    assert_eq!(both.levels.len(), 4);

    let balance = |gains| SoundSummary::of(&tone(1000.0, gains, 0.5)).balance;
    assert_eq!(balance([0.5, 0.0]), -1.0);
    assert_eq!(balance([0.0, 0.5]), 1.0);
    assert!(SoundSummary::of(&tone(1000.0, [1.5, 1.5], 0.5)).clipped_samples > 1000);
}

#[test]
fn tells_low_middle_and_high_sounds_apart() {
    let of = |hz| SoundSummary::of(&tone(hz, [0.5, 0.5], 0.5));
    assert!(of(60.0).low_share > 0.6);
    assert!(of(1000.0).middle_share > 0.6);
    assert!(of(12000.0).high_share > 0.6);
}

#[test]
fn finds_the_silent_part_and_when_it_starts() {
    let mut frames = tone(1000.0, [0.5, 0.5], 0.5);
    frames.resize(frames.len() * 2, [0.0; 2]);
    let half = SoundSummary::of(&frames);
    assert_eq!(half.silent_sec, 0.5);
    assert_eq!(half.levels.len(), 4);
    assert!(half.levels[1].rms_db > SILENCE_DB);
    assert_eq!(half.levels[2].start_sec, 0.5);
    assert!(half.levels[2].rms_db < SILENCE_DB);

    let nothing = SoundSummary::of(&[]);
    assert!(nothing.levels.is_empty());
    assert!(nothing.peak_db < SILENCE_DB && nothing.rms_db < SILENCE_DB);
}

#[test]
fn a_recording_is_the_mix_from_its_start_until_it_is_taken() {
    let mut engine = AudioEngine::new(None);
    let stream = open(&mut engine, &tone(1000.0, [0.5, 0.25], 0.1));
    engine.play(stream, 0);
    engine.mix(100);
    engine.start_recording();
    let mixed = engine.mix(1000).to_vec();
    assert_eq!(engine.take_recording(), mixed);
    engine.mix(1000);
    assert_eq!(engine.take_recording().len(), 0);
}
