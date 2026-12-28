use std::path::Path;
use std::process::Command;

use plana_audio::{AudioEngine, Frame, Sound, SoundCategory};
use plana_cooker::video::{cook_video_data, cook_video_file};
use plana_core::AUDIO_SAMPLE_RATE_HZ;
use plana_core::uuid::Uuid;
use plana_runtime::video::VideoClip;

use super::{NO_SOUND, TWO_COLORS};

#[test]
fn only_av1_in_ivf_is_cooked() {
    let problem = |ivf: &[u8]| {
        let cooked = cook_video_data(ivf, &NO_SOUND, Uuid::NIL);
        cooked.err().unwrap().message
    };
    let changed = |place: usize, bytes: &[u8]| {
        let mut ivf = TWO_COLORS.to_vec();
        ivf[place..place + bytes.len()].copy_from_slice(bytes);
        problem(&ivf)
    };
    problem(&[7; 64]);
    problem(&TWO_COLORS[..TWO_COLORS.len() - 10]);
    problem(&TWO_COLORS[..32]);
    assert!(changed(8, b"VP90").contains("VP90"));
    assert!(changed(12, &[63, 0]).contains("63x64"));

    // The time of the second frame, behind the size and the bytes of the first.
    let first_size = u32::from_le_bytes(*TWO_COLORS[32..].first_chunk().unwrap());
    let second_time = 32 + 12 + first_size as usize + 4;
    let late = |ticks: u64| changed(second_time, &ticks.to_le_bytes());
    assert!(late(1 << 20).contains("not in presentation order"));
    let days: u32 = 24 * 60 * 60;
    assert!(changed(20, &days.to_le_bytes()).contains("longer than"));
    assert!(changed(20, &u32::MAX.to_le_bytes()).contains("longer than"));
}

fn has_ffmpeg() -> bool {
    let found = which::which("ffmpeg").is_ok();
    if !found {
        eprintln!("skipped: ffmpeg is not on PATH; only cooking a video needs it");
    }
    found
}

fn make_test_video(path: &Path, sound: &[&str]) {
    let mut ffmpeg = Command::new("ffmpeg");
    ffmpeg.args(["-nostdin", "-v", "error", "-y", "-f", "lavfi", "-i"]);
    ffmpeg.arg("testsrc2=size=96x64:rate=10:duration=0.5");
    ffmpeg.args(sound).args(["-pix_fmt", "yuv420p"]).arg(path);
    assert!(ffmpeg.status().unwrap().success());
}

#[test]
fn ffmpeg_turns_an_exported_video_into_av1_once() {
    if !has_ffmpeg() {
        return;
    }
    let folder = tempfile::tempdir().unwrap();
    let source = folder.path().join("intro.mp4");
    let output = folder.path().join("cooked");
    make_test_video(
        &source,
        &["-f", "lavfi", "-i", "sine=duration=0.5", "-shortest"],
    );
    let cook =
        |force| cook_video_file(&source, &output, Some("game://videos/intro"), force).unwrap();
    let fresh = cook(false).fresh.unwrap();
    assert_eq!((fresh.header.width, fresh.header.height), (96, 64));
    assert_eq!((fresh.frame_count, fresh.header.duration_us), (5, 500_000));
    assert!(cook(false).fresh.is_none());
    assert!(cook(true).fresh.is_some());
    assert!(cook_video_file(&source, &output, Some("videos/x"), false).is_err());

    let silent = folder.path().join("silent.mp4");
    make_test_video(&silent, &[]);
    cook_video_file(&silent, &output, Some("game://videos/silent"), false).unwrap();
}

#[test]
fn a_sound_that_starts_after_the_picture_stays_late() {
    if !has_ffmpeg() {
        return;
    }
    let folder = tempfile::tempdir().unwrap();
    let source = folder.path().join("late.mkv");
    let late = [
        "-itsoffset",
        "0.25",
        "-f",
        "lavfi",
        "-i",
        "sine=duration=0.25",
    ];
    make_test_video(&source, &late);
    let output = folder.path().join("cooked");
    let cooked = cook_video_file(&source, &output, Some("game://videos/late"), false).unwrap();
    let bytes = std::fs::read(folder.path().join(cooked.cooked_path)).unwrap();
    let sound = Sound::parse(VideoClip::parse(&bytes).unwrap().sound).unwrap();

    let mut engine = AudioEngine::new(None);
    let stream = engine
        .open_stream(&sound.into(), SoundCategory::Effects, "late")
        .unwrap();
    engine.play(stream, 0);
    let mut loudest_of_next_fifth = || {
        let mixed: &[Frame] = engine.mix(AUDIO_SAMPLE_RATE_HZ / 5);
        mixed.as_flattened().iter().copied().fold(0.0, f32::max)
    };
    assert!(loudest_of_next_fifth() < 0.001);
    assert!(loudest_of_next_fifth() > 0.05);
}
