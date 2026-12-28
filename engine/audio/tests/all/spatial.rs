use std::f64::consts::TAU;

use plana_audio::{
    AudioEngine, Frame, HeadphoneFilters, SoundCategory, SpatialAttenuation, SpatialMix,
    decibels_to_gain,
};
use plana_core::math::Vec3;

use crate::support::{SAMPLE_RATE_HZ, TICK_FRAMES, mix_ticks, open, sound};

const TICK: usize = TICK_FRAMES as usize;

fn filter_file() -> Vec<u8> {
    let content = concat!(env!("CARGO_MANIFEST_DIR"), "/../content");
    std::fs::read(format!("{content}/audio/headphones/ku100.filters")).unwrap()
}

fn headphone_engine() -> AudioEngine {
    let mut engine = AudioEngine::new(Some(HeadphoneFilters::parse(&filter_file()).unwrap()));
    engine.set_headphones(true);
    engine
}

fn assert_near(value: f32, expected: f32) {
    assert!((value - expected).abs() < 1.0e-5, "{value}, not {expected}");
}

#[test]
fn a_sound_is_full_up_close_fades_with_distance_and_is_silent_from_its_max_distance() {
    let attenuation = SpatialAttenuation {
        min_distance_m: 1.0,
        max_distance_m: 11.0,
    };
    let gain = |z: f32| SpatialMix::at(Vec3::new(0.0, 0.0, z), &attenuation).gain;
    for (z, expected) in [
        (-0.5, 1.0),
        (-1.0, 1.0),
        (-2.0, 0.45),
        (-6.0, 1.0 / 12.0),
        (-11.0, 0.0),
        (20.0, 0.0),
    ] {
        assert_near(gain(z), expected);
    }
    let close = SpatialAttenuation {
        min_distance_m: 0.0,
        max_distance_m: 5.0,
    };
    assert_eq!(SpatialMix::at(Vec3::ZERO, &close).gain, 1.0);
}

#[test]
fn a_sound_pans_by_how_far_to_the_side_it_is_never_by_front_back_or_height() {
    for (at, pan) in [
        ([3.0, 0.0, 0.0], 1.0),
        ([-3.0, 0.0, 0.0], -1.0),
        ([3.0, 0.0, -4.0], 0.6),
        ([0.0, 0.0, -4.0], 0.0),
        ([0.0, 0.0, 4.0], 0.0),
        ([0.0, 4.0, 0.0], 0.0),
        ([0.0, 0.0, 0.0], 0.0),
    ] {
        let mix = SpatialMix::at(at.into(), &SpatialAttenuation::default());
        assert_near(mix.direction.x, pan);
    }
    assert_eq!(decibels_to_gain(0.0), 1.0);
    assert_near(decibels_to_gain(-20.0), 0.1);
}

#[test]
fn a_stream_is_heard_at_its_gain_with_the_far_side_turned_down_by_its_pan() {
    let mut engine = AudioEngine::new(None);
    let stream = open(&mut engine, &[[0.5; 2]; TICK]);
    engine.set_stream_mix(
        stream,
        SpatialMix {
            gain: 0.5,
            direction: Vec3::X,
        },
    );
    engine.play(stream, 0);
    let heard = mix_ticks(&mut engine, 1);
    assert_eq!((heard[0], heard[TICK - 1]), ([0.0, 0.25], [0.0, 0.25]));
    let shown = engine.inspect()["streams"][0].clone();
    assert_eq!(shown["gain"].as_f32(), Some(0.5));
    assert_eq!(shown["pan"].as_f32(), Some(1.0));
    assert!(!engine.is_at_end(stream));
    mix_ticks(&mut engine, 1);
    assert!(engine.is_at_end(stream));
}

#[test]
fn a_category_gain_turns_its_own_streams_down_and_the_master_gain_all_of_them() {
    let mut engine = AudioEngine::new(None);
    engine.set_category_gain(SoundCategory::Music, 0.5);
    let mut play = |level: f32, category| {
        let sound = sound(&vec![[level; 2]; TICK * 4]);
        let stream = engine.open_stream(&sound, category, "constant").unwrap();
        engine.play(stream, 0);
        stream
    };
    let music = play(0.4, SoundCategory::Music);
    play(0.1, SoundCategory::Effects);
    let level = |engine: &mut AudioEngine| engine.mix(TICK_FRAMES)[TICK - 1][0];
    assert_near(level(&mut engine), 0.3);
    engine.set_stream_mix(music, SpatialMix::of_gain(0.5));
    assert_near(level(&mut engine), 0.2);
    engine.set_category_gain(SoundCategory::Music, 0.0);
    assert_near(level(&mut engine), 0.1);
    engine.set_master_gain(0.5);
    assert_near(level(&mut engine), 0.05);
}

#[test]
fn a_low_pass_muffles_a_high_tone_and_lets_a_low_one_pass() {
    let loudness = |pitch_hz: f64, cutoff_hz: Option<f32>| {
        let mut engine = AudioEngine::new(None);
        let tone: Vec<Frame> = (0..4800)
            .map(|frame| {
                [(0.5 * (TAU * pitch_hz * f64::from(frame) / SAMPLE_RATE_HZ).sin()) as f32; 2]
            })
            .collect();
        let stream = open(&mut engine, &tone);
        if let Some(cutoff_hz) = cutoff_hz {
            engine.set_stream_low_pass(stream, cutoff_hz);
            let shown = engine.inspect()["streams"][0]["low_pass_hz"].clone();
            assert_eq!(shown.as_f32(), Some(cutoff_hz));
        }
        engine.play(stream, 0);
        let heard = &engine.mix(4800)[2400..];
        let energy: f32 = heard.iter().map(|[left, _]| left * left).sum();
        (energy / heard.len() as f32).sqrt()
    };
    let open = loudness(8000.0, None);
    assert!(open > 0.3);
    assert!(loudness(8000.0, Some(500.0)) < open * 0.05);
    assert!(loudness(100.0, Some(500.0)) > loudness(100.0, None) * 0.9);
}

#[test]
fn a_volume_and_direction_that_jump_between_ticks_are_heard_without_a_jump() {
    let largest_step = |mut engine: AudioEngine| {
        let stream = open(&mut engine, &vec![[0.5; 2]; TICK * 8]);
        let mix = |gain, direction| SpatialMix { gain, direction };
        engine.set_stream_mix(stream, mix(1.0, Vec3::NEG_X));
        engine.play(stream, 0);
        let mut heard = mix_ticks(&mut engine, 1);
        engine.set_stream_mix(stream, mix(0.25, Vec3::X));
        heard.extend(mix_ticks(&mut engine, 1));
        let steps = heard[TICK - 1..].windows(2);
        steps
            .flat_map(|pair| [0, 1].map(|side| (pair[1][side] - pair[0][side]).abs()))
            .fold(0.0, f32::max)
    };
    assert!(largest_step(AudioEngine::new(None)) < 0.005);
    assert!(largest_step(headphone_engine()) < 0.05);
}

/// A click heard from a direction.
fn click(mut engine: AudioEngine, direction: Vec3) -> Vec<Frame> {
    let mut frames = [[0.0; 2]; 256];
    frames[0] = [1.0; 2];
    let stream = open(&mut engine, &frames);
    engine.set_stream_mix(
        stream,
        SpatialMix {
            gain: 1.0,
            direction,
        },
    );
    engine.play(stream, 0);
    engine.mix(256).to_vec()
}

fn energy(frames: &[Frame], side: usize) -> f32 {
    frames.iter().map(|frame| frame[side] * frame[side]).sum()
}

#[test]
fn headphones_tell_front_from_back_and_above_from_below_and_hear_the_near_side_first() {
    let difference = |a: Vec<Frame>, b: Vec<Frame>| -> f32 {
        let pairs = a.as_flattened().iter().zip(b.as_flattened());
        pairs.map(|(a, b)| (a - b) * (a - b)).sum()
    };
    let hear = |direction| click(headphone_engine(), direction);
    assert_eq!(
        headphone_engine().inspect()["headphones"].as_bool(),
        Some(true)
    );
    assert!(difference(hear(Vec3::NEG_Z), hear(Vec3::Z)) > 0.2);
    assert!(difference(hear(Vec3::Y), hear(Vec3::NEG_Y)) > 0.2);
    let speakers = |direction| click(AudioEngine::new(None), direction);
    assert_eq!(difference(speakers(Vec3::NEG_Z), speakers(Vec3::Z)), 0.0);

    let front = hear(Vec3::NEG_Z);
    assert_near(energy(&front, 0), energy(&front, 1));
    let right = hear(Vec3::X);
    assert!(energy(&right, 1) > energy(&right, 0) * 10.0);
    let arrival = |side: usize| {
        let mut frames = right.iter();
        frames.position(|frame| frame[side].abs() > 0.05).unwrap()
    };
    assert!(arrival(0) > arrival(1) + 20);
}

#[test]
fn headphone_filters_that_are_damaged_or_for_another_sample_rate_are_refused() {
    let file = filter_file();
    let mut slower = file.clone();
    slower[4..8].copy_from_slice(&44100_u32.to_le_bytes());
    let mut endless = file.clone();
    endless[12..20].fill(0xFF);
    let mut late = file.clone();
    late[20..22].copy_from_slice(&i16::MAX.to_le_bytes());
    for damaged in [
        &file[..file.len() - 1],
        &file[..3],
        &slower,
        &endless,
        &late,
    ] {
        assert!(HeadphoneFilters::parse(damaged).is_err());
    }
}

#[test]
fn a_room_adds_a_tail_that_lasts_as_long_as_its_decay_and_nothing_when_it_is_dry() {
    let tail_energy = |decay_sec: f32, wet_gain: f32, from_sec: f64, to_sec: f64| {
        let mut engine = AudioEngine::new(None);
        let mut frames = vec![[0.0; 2]; 48000];
        frames[0] = [1.0; 2];
        let stream = open(&mut engine, &frames);
        engine.set_stream_through_effects(stream);
        engine.set_effects_reverb(decay_sec, wet_gain);
        engine.play(stream, 0);
        let shown = engine.inspect();
        assert_eq!(shown["effects_reverb"]["wet_gain"].as_f32(), Some(wet_gain));
        assert_eq!(shown["streams"][0]["through_effects"].as_bool(), Some(true));
        let at = |sec: f64| (sec * SAMPLE_RATE_HZ) as usize;
        energy(&engine.mix(48000)[at(from_sec)..at(to_sec)], 0)
    };
    assert_eq!(tail_energy(1.0, 0.0, 0.01, 1.0), 0.0);
    let long = tail_energy(2.0, 1.0, 0.4, 0.6);
    assert!(long > 1.0e-4);
    assert!(tail_energy(0.2, 1.0, 0.4, 0.6) < long * 1.0e-3);
}

#[test]
fn a_sound_whose_gain_is_no_number_does_not_spoil_the_later_ones() {
    let mut engine = AudioEngine::new(None);
    let broken = open(&mut engine, &vec![[0.5; 2]; TICK_FRAMES as usize]);
    engine.set_stream_through_effects(broken);
    engine.set_stream_mix(broken, SpatialMix::of_gain(f32::NAN));
    engine.play(broken, 0);
    mix_ticks(&mut engine, 1);
    engine.close_stream(broken);
    // Longer than any delay of the reverb.
    mix_ticks(&mut engine, 60);

    let music = open(&mut engine, &vec![[0.5; 2]; TICK_FRAMES as usize * 2]);
    engine.play(music, 0);
    let heard = mix_ticks(&mut engine, 2);
    assert!(
        heard.as_flattened().iter().all(|sample| sample.is_finite()),
        "the mix is still no number a second after the broken sound"
    );
}
