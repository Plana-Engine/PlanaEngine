use std::sync::Arc;

use plana_audio::{AudioEngine, Sound, SoundCategory};
use plana_core::AUDIO_SAMPLE_RATE_HZ;
use plana_core::error::ErrorCode;
use plana_core::logging::capture;

use crate::support::{
    TICK_FRAMES, is_silent, largest_difference, mix_ticks, open, signal, sound, wav,
};

const TICK: u64 = TICK_FRAMES as u64;

#[test]
fn plays_a_sound_sample_exact_and_keeps_a_frame_clock() {
    let mut engine = AudioEngine::new(None);
    let signal = signal(TICK_FRAMES * 20);
    let music = open(&mut engine, &signal);
    assert_eq!(engine.stream_length_frames(music), TICK * 20);
    assert!(!engine.is_playing(music));

    assert!(is_silent(&mix_ticks(&mut engine, 2)));
    assert_eq!(engine.clock_frames(), TICK * 2);
    assert_eq!(engine.stream_cursor_frames(music), 0);

    engine.play(music, 0);
    assert!(engine.is_playing(music));
    assert_eq!(
        mix_ticks(&mut engine, 5),
        signal[..TICK_FRAMES as usize * 5]
    );
    assert_eq!(engine.stream_cursor_frames(music), TICK * 5);

    engine.pause(music);
    assert!(is_silent(&mix_ticks(&mut engine, 1)));
    assert_eq!(engine.stream_cursor_frames(music), TICK * 5);
    assert_eq!(engine.clock_frames(), TICK * 8);

    let shown = engine.inspect();
    assert!(shown["output"].is_null());
    assert_eq!(shown["sample_rate"].as_u32(), Some(AUDIO_SAMPLE_RATE_HZ));
    assert_eq!(
        shown["streams"][0]["cursor_frames"].as_u64(),
        Some(TICK * 5)
    );
    assert!(shown["codec"].as_str().unwrap().contains("libopus"));

    engine.close_stream(music);
    assert_eq!(engine.stream_count(), 0);
}

#[test]
fn loud_sounds_together_are_turned_down_instead_of_clipped_then_the_mix_returns_to_normal() {
    let mut engine = AudioEngine::new(None);
    for (level, ticks) in [(0.8, 2), (0.8, 2), (0.25, 80)] {
        let stream = open(&mut engine, &vec![[level; 2]; TICK_FRAMES as usize * ticks]);
        engine.play(stream, 0);
    }
    let together = mix_ticks(&mut engine, 2);
    let mut samples = together.as_flattened().iter();
    assert!(samples.all(|sample| (0.99..=1.0 + 1.0e-6).contains(sample)));
    let after = mix_ticks(&mut engine, 1);
    assert!(after[0][0] < 0.25);
    assert!(after.last().unwrap()[0] > after[0][0]);
    mix_ticks(&mut engine, 60);
    assert_eq!(mix_ticks(&mut engine, 1), [[0.25; 2]; TICK_FRAMES as usize]);
}

#[test]
fn a_seek_gives_the_same_samples_whatever_the_previous_position() {
    const TARGET: u64 = TICK * 12 + 123;
    let signal = signal(TICK_FRAMES * 30);
    for (start_frame, ticks_before) in [(0, 1), (TICK * 20, 4), (5, 0)] {
        let mut engine = AudioEngine::new(None);
        let music = open(&mut engine, &signal);
        engine.seek_to_frame(music, start_frame);
        engine.play(music, 0);
        mix_ticks(&mut engine, ticks_before);
        engine.seek_to_frame(music, TARGET);
        assert_eq!(engine.stream_cursor_frames(music), TARGET);
        let heard = mix_ticks(&mut engine, 3);
        assert_eq!(heard, signal[TARGET as usize..][..heard.len()]);
    }
}

#[test]
fn a_play_with_a_delay_starts_on_the_exact_frame() {
    const DELAY: usize = TICK_FRAMES as usize + 123;
    let mut engine = AudioEngine::new(None);
    let signal = signal(TICK_FRAMES * 10);
    let music = open(&mut engine, &signal);
    mix_ticks(&mut engine, 1);

    engine.play(music, DELAY as u64);
    let heard = mix_ticks(&mut engine, 3);
    assert!(is_silent(&heard[..DELAY]));
    assert_eq!(heard[DELAY..], signal[..heard.len() - DELAY]);
    assert_eq!(engine.stream_cursor_frames(music), TICK * 3 - DELAY as u64);

    engine.pause(music);
    engine.seek_to_frame(music, 0);
    engine.play(music, 0);
    assert_eq!(mix_ticks(&mut engine, 1), signal[..TICK_FRAMES as usize]);
}

#[test]
fn a_sound_stops_at_its_end_and_a_new_play_starts_it_from_the_beginning() {
    let mut engine = AudioEngine::new(None);
    let signal = signal(TICK_FRAMES + 100);
    let music = open(&mut engine, &signal);
    engine.play(music, 0);
    let heard = mix_ticks(&mut engine, 2);
    assert_eq!(heard[..signal.len()], signal);
    assert!(is_silent(&heard[signal.len()..]));
    assert!(engine.is_at_end(music) && !engine.is_playing(music));

    engine.play(music, 0);
    assert!(!engine.is_at_end(music));
    assert_eq!(mix_ticks(&mut engine, 1), signal[..TICK_FRAMES as usize]);
}

#[test]
fn a_looping_sound_goes_on_from_its_first_frame_without_a_gap() {
    let mut engine = AudioEngine::new(None);
    let signal = signal(300);
    let hum = open(&mut engine, &signal);
    engine.set_stream_looping(hum, true);
    engine.play(hum, 0);
    let heard = mix_ticks(&mut engine, 3);
    let expected: Vec<_> = signal.iter().copied().cycle().take(heard.len()).collect();
    assert_eq!(heard, expected);
    assert!(engine.is_playing(hum));
}

#[test]
fn reads_wav_files_of_other_formats() {
    let signal = signal(TICK_FRAMES * 6);
    let folder = tempfile::tempdir().unwrap();
    let path = folder.path().join("signal.wav");
    std::fs::write(&path, plana_audio::encode_wav_pcm16(&signal).unwrap()).unwrap();
    let pcm16 = Arc::new(Sound::parse(std::fs::read(&path).unwrap()).unwrap());
    assert_eq!(pcm16.frame_count(), TICK * 6);
    let mut engine = AudioEngine::new(None);
    let music = engine
        .open_stream(&pcm16, SoundCategory::Music, "signal.wav")
        .unwrap();
    engine.play(music, 0);
    assert!(largest_difference(&mix_ticks(&mut engine, 6), &signal) <= 1.0 / 16384.0);

    // Mono is heard on both sides; a slower file keeps its length in seconds.
    let ramp: Vec<f32> = (0..441).map(|sample| sample as f32 / 441.0).collect();
    let mono = Arc::new(Sound::parse(wav(&ramp, 1, 44100)).unwrap());
    assert_eq!(mono.frame_count(), 480);
    let stream = engine
        .open_stream(&mono, SoundCategory::Effects, "ramp")
        .unwrap();
    engine.play(stream, 0);
    let heard = engine.mix(480);
    assert!(heard.iter().all(|[left, right]| left == right));
    assert!((heard[240][0] - 0.5).abs() < 1.0e-3);
}

#[test]
fn refuses_what_is_no_sound() {
    for bytes in [
        Vec::new(),
        vec![0x5A; 64],
        wav(&[], 2, 48000),
        wav(&[0.0; 6], 6, 48000),
    ] {
        let error = Sound::parse(bytes).err().unwrap();
        assert_eq!(error.code, ErrorCode::InvalidData);
        assert_ne!(error.message, "");
    }
}

#[test]
fn a_command_to_a_closed_stream_is_reported() {
    let mut engine = AudioEngine::new(None);
    let stream = engine
        .open_stream(&sound(&[[0.0; 2]]), SoundCategory::Ui, "click")
        .unwrap();
    engine.close_stream(stream);
    let ((), lines) = capture(|| engine.play(stream, 0));
    assert_eq!(lines[0].1, "cannot play audio stream 1: it is not open");
}
