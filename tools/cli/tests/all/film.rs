use std::path::Path;
use std::process::Output;

use plana_agent::picture_file::read_png;
use plana_core::json::Json;
use plana_core::json_object;
use plana_platform::platform::PlatformMode;
use plana_runtime::config::GraphicsMode;
use tempfile::TempDir;

use crate::agents::{plana, request};
use crate::{config, parse};

fn write_movie(content: &TempDir, movie: &Path, arguments: &[&str]) -> Output {
    let mut plana = plana(content.path());
    plana.arg("--write-movie").arg(movie).args(arguments);
    plana.output().unwrap()
}

/// `true` where nothing can be drawn.
fn is_skipped(output: &Output) -> bool {
    let log = String::from_utf8_lossy(&output.stderr);
    let cannot_draw = log.contains("the renderer did not start");
    if cannot_draw {
        println!("SKIP: {log}");
    }
    cannot_draw
}

fn count_files(folder: &Path) -> usize {
    std::fs::read_dir(folder).unwrap().count()
}

#[test]
fn drawing_without_a_window_is_asked_for() {
    assert_eq!(config("--frames 1").graphics.mode, GraphicsMode::InWindow);
    assert_eq!(config("--window").graphics.mode, GraphicsMode::InWindow);
    for asked in ["--render", "--write-movie film"] {
        assert_eq!(parse(asked).mode(), PlatformMode::Headless);
        assert_eq!(config(asked).graphics.mode, GraphicsMode::Required);
        let screen = format!("{asked} --ui-screen engine://ui/pause_menu.ui.json");
        assert!(config(&screen).ui.screen.is_some());
    }
}

#[test]
fn a_film_has_every_frame_and_its_sound() {
    let folder = TempDir::new().unwrap();
    let movie = folder.path().join("films/first");
    let steps = request(1, "sim_step", json_object! { "Frames": 2 });
    let mut arguments: Vec<_> = "--frames 3 --frame-rate 30 --width 160 --height 90 --rpc"
        .split(' ')
        .collect();
    arguments.push(&steps);
    let output = write_movie(&folder, &movie, &arguments);
    if is_skipped(&output) {
        return;
    }
    assert!(output.status.success(), "{output:?}");
    // The frames, audio.wav and movie.json.
    assert_eq!(count_files(&movie), 3 + 2);
    let picture = read_png(&movie.join("frame_000002.png")).unwrap();
    assert_eq!((picture.width, picture.height), (160, 90));

    let told = std::fs::read(movie.join("movie.json")).unwrap();
    let told = Json::parse(&told).unwrap();
    assert_eq!(told.get("FrameCount").as_u64(), Some(3));
    assert_eq!(told.get("FrameRate").as_f64(), Some(30.0));
    assert_eq!(told.get("AudioFrameCount").as_u64(), Some(48_000 / 10));
    let first = told.get("CaptureMetadata").get("Frame");
    assert_eq!(
        first.as_u64(),
        Some(3),
        "the two frames before are not in it"
    );
    let sound = std::fs::metadata(movie.join("audio.wav")).unwrap().len();
    assert!(sound > 48_000 / 10 * 4, "{sound} bytes");

    let again = write_movie(&folder, &movie, &arguments);
    assert_eq!(again.status.code(), Some(1), "{again:?}");
    assert_eq!(count_files(&movie), 3 + 2);
}

#[test]
fn a_film_without_frames_is_refused() {
    let folder = TempDir::new().unwrap();
    let movie = folder.path().join("film");
    let output = write_movie(&folder, &movie, &["--frames", "0"]);
    if !is_skipped(&output) {
        assert_eq!(output.status.code(), Some(1), "{output:?}");
        assert!(!movie.exists());
    }
}
