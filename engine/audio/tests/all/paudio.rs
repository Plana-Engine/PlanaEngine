//! The test music is a quiet pad with a sharp click every half second, so that the clicks can be found after the lossy
//! round trip.

use std::f64::consts::TAU;
use std::sync::{Arc, LazyLock};

use plana_asset::format::{AssetKind, AudioHeader, Container, chunk};
use plana_audio::{AudioEngine, Frame, Sound, SoundCategory, StreamHandle};
use plana_cooker::audio::{DEFAULT_BITRATE_KBPS, DecodedAudio, cook_audio_data, cook_audio_file};
use plana_core::error::ErrorCode;
use plana_core::json::Json;
use plana_core::uuid::Uuid;

use crate::support::{SAMPLE_RATE_HZ, TICK_FRAMES, is_silent, largest_difference, mix_ticks, wav};

const FRAMES: usize = 12 * 48000;
const CLICK_SPACING: usize = 24000;
const FIRST_CLICK: usize = 1000;

static SOURCE: LazyLock<Vec<Frame>> = LazyLock::new(|| {
    let wave = |hz: f64, frame: usize| (TAU * hz * frame as f64 / SAMPLE_RATE_HZ).sin();
    (0..FRAMES)
        .map(|frame| {
            let mut value = 0.05 * wave(220.0, frame);
            if let Some(since) = frame.checked_sub(FIRST_CLICK).map(|at| at % CLICK_SPACING)
                && since < 96
            {
                value += 0.8 * wave(3000.0, since);
            }
            [value as f32; 2]
        })
        .collect()
});

static COOKED: LazyLock<Vec<u8>> = LazyLock::new(|| {
    let audio = DecodedAudio {
        channels: 2,
        samples: SOURCE.as_flattened().to_vec(),
    };
    let cooked = cook_audio_data(&audio, Uuid::default(), DEFAULT_BITRATE_KBPS).unwrap();
    assert_eq!(cooked.total_frames, FRAMES as u64);
    cooked.cooked.bytes
});

fn open(engine: &mut AudioEngine, bytes: &[u8]) -> StreamHandle {
    let sound = Arc::new(Sound::parse(bytes.to_vec()).unwrap());
    engine
        .open_stream(&sound, SoundCategory::Effects, "clicks")
        .unwrap()
}

/// The first loud frame around each place where a click should be.
fn find_clicks(frames: &[Frame]) -> Vec<Option<usize>> {
    (FIRST_CLICK..FRAMES)
        .step_by(CLICK_SPACING)
        .map(|expected| {
            let mut around = expected - 200..expected + 200;
            around.find(|&frame| frames[frame][0].abs() > 0.3)
        })
        .collect()
}

#[test]
fn a_cooked_sound_plays_back_with_its_clicks_on_the_same_frames() {
    assert!(COOKED.len() < 12 * 25000);
    let mut engine = AudioEngine::new(None);
    let music = open(&mut engine, &COOKED);
    assert_eq!(engine.stream_length_frames(music), FRAMES as u64);
    assert_eq!(
        engine.inspect().get("Streams").at(0).get("Source").as_str(),
        Some("paudio")
    );
    engine.play(music, 0);
    let played = mix_ticks(&mut engine, FRAMES as u32 / TICK_FRAMES);
    assert_eq!(engine.stream_cursor_frames(music), FRAMES as u64);

    let clicks = find_clicks(&SOURCE);
    assert!(clicks.iter().all(Option::is_some));
    assert_eq!(find_clicks(&played), clicks);

    let (mut signal, mut noise) = (0.0, 0.0);
    for (source, played) in SOURCE.as_flattened().iter().zip(played.as_flattened()) {
        signal += f64::from(*source).powi(2);
        noise += f64::from(played - source).powi(2);
    }
    assert!(10.0 * (signal / noise).log10() > 20.0);

    assert!(is_silent(&mix_ticks(&mut engine, 2)));
    assert!(!engine.is_playing(music));
}

#[test]
fn a_seek_in_a_cooked_sound_gives_the_same_samples_whatever_the_previous_position() {
    const TARGET: usize = 5 * 48000 + 777;
    let read_after_seek = |start_frame: usize, ticks: u32| {
        let mut engine = AudioEngine::new(None);
        let music = open(&mut engine, &COOKED);
        engine.seek_to_frame(music, start_frame as u64);
        engine.play(music, 0);
        mix_ticks(&mut engine, ticks);
        engine.seek_to_frame(music, TARGET as u64);
        mix_ticks(&mut engine, 30)
    };
    let from_start = read_after_seek(0, 3);
    assert_eq!(from_start, read_after_seek(9 * 48000, 10));
    assert_eq!(from_start, read_after_seek(TARGET - 100, 1));

    let mut engine = AudioEngine::new(None);
    let music = open(&mut engine, &COOKED);
    engine.play(music, 0);
    let continuous = mix_ticks(&mut engine, TARGET as u32 / TICK_FRAMES + 31);
    let same_part = &continuous[TARGET..][..from_start.len()];
    assert!(largest_difference(&from_start, same_part) < 0.05);
}

#[test]
fn a_sound_file_goes_through_the_cooker_into_the_mixer() {
    let folder = tempfile::tempdir().unwrap();
    let source = folder.path().join("tone.wav");
    let tone: Vec<f32> = (0..44100)
        .map(|sample| (0.5 * (TAU * 440.0 * f64::from(sample) / 44100.0).sin()) as f32)
        .collect();
    std::fs::write(&source, wav(&tone, 1, 44100)).unwrap();
    let cooked = folder.path().join("cooked");
    let summary = cook_audio_file(&source, &cooked, None, DEFAULT_BITRATE_KBPS, false).unwrap();
    assert!((47990..=48010).contains(&summary.total_frames));
    let manifest = std::fs::read(cooked.join("asset_manifest.json")).unwrap();
    let manifest = Json::parse(&manifest).unwrap();
    let entry = &manifest.get("Assets").get("engine://music/tone.wav");
    assert_eq!(entry.get("Kind").as_str(), Some("Audio"));

    let file = format!("{}.passet", summary.content_hash);
    let mut engine = AudioEngine::new(None);
    let tone = open(&mut engine, &std::fs::read(cooked.join(file)).unwrap());
    engine.play(tone, 0);
    let heard = mix_ticks(&mut engine, 20);
    assert!(heard.iter().all(|[left, right]| left == right));
    assert!(heard.iter().any(|[left, _]| left.abs() > 0.4));
}

fn damage(change: impl FnOnce(&mut AudioHeader, &mut u32)) -> Vec<u8> {
    let container = Container::open(&COOKED, &[AssetKind::Audio]).unwrap();
    let mut header: AudioHeader = container.record(chunk::AUDIO_HEADER).unwrap();
    let packets = container
        .chunks
        .iter()
        .find(|entry| entry.chunk_id == chunk::AUDIO_PACKETS)
        .unwrap();
    let mut packet_count = packets.param1;
    change(&mut header, &mut packet_count);
    let chunks = [
        plana_asset::format::Chunk::new(chunk::AUDIO_HEADER, bytemuck::bytes_of(&header)),
        plana_asset::format::Chunk {
            id: chunk::AUDIO_PACKETS,
            param0: packets.param0,
            param1: packet_count,
            payload: container.payload(packets).unwrap(),
        },
    ];
    plana_asset::format::serialize_container(AssetKind::Audio, Uuid::default(), &chunks)
        .unwrap()
        .bytes
}

#[test]
fn a_damaged_cooked_sound_is_refused() {
    let refusal = |bytes: Vec<u8>| Sound::parse(bytes).err().unwrap();
    let half = refusal(COOKED[..COOKED.len() / 2].to_vec());
    assert_eq!(half.code, ErrorCode::InvalidData);
    let claims = refusal(damage(|_, packets| *packets = u32::MAX));
    assert!(claims.message.contains("claims"));
    let past_end = refusal(damage(|_, packets| *packets += 1));
    assert!(past_end.message.contains("runs past"));
    let endless = refusal(damage(|header, _| header.total_frames = u64::MAX));
    assert!(endless.message.contains("claims"));
    refusal(damage(|header, _| header.channel_count = 3));
    refusal(damage(|header, _| header.pre_skip_samples = u32::MAX));
}

#[test]
fn damaged_packets_are_heard_as_silence_or_noise_and_never_stop_the_mixer() {
    let mut bytes = COOKED.clone();
    let container = Container::open(&COOKED, &[AssetKind::Audio]).unwrap();
    let entry = container
        .chunks
        .iter()
        .find(|entry| entry.chunk_id == chunk::AUDIO_PACKETS)
        .unwrap();
    let mut at = entry.offset_bytes as usize;
    for packet in 0..entry.param1 as usize {
        let length = usize::from(u16::from_le_bytes([bytes[at], bytes[at + 1]]));
        for byte in &mut bytes[at + 2..at + 2 + length] {
            *byte = byte.wrapping_mul(31).wrapping_add(packet as u8);
        }
        at += 2 + length;
    }
    let mut engine = AudioEngine::new(None);
    let music = open(&mut engine, &bytes);
    engine.play(music, 0);
    let heard = mix_ticks(&mut engine, FRAMES as u32 / TICK_FRAMES);
    assert!(heard.as_flattened().iter().all(|sample| sample.is_finite()));
}
