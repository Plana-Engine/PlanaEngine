//! What the engine tells about where the time goes.

use std::cell::Cell;
use std::thread::sleep;
use std::time::Duration;

use plana_core::json::Json;
use plana_world::system::SystemStage;
use plana_world::world::World;

use crate::arena::Play;

const STALL: Duration = Duration::from_millis(100);
const STALL_MS: f64 = 100.0;

/// Stalls far longer than anything else takes, so that a slow machine measures the same order.
fn play_with_a_stall_in_frame(stalled: u64, warmup_frames: u64) -> Play {
    let mut play = Play::with(|config| config.warmup_frames = warmup_frames);
    let runs = Cell::new(0);
    play.systems()
        .add(SystemStage::PostPhysics, move |_: &mut World| {
            runs.set(runs.get() + 1);
            if runs.get() == stalled {
                sleep(STALL);
            }
        })
        .named("stall");
    play.frames(6);
    play
}

fn number(json: &Json) -> f64 {
    json.as_f64().unwrap()
}

#[test]
fn the_system_that_made_the_slowest_frame_slow_is_named() {
    let play = play_with_a_stall_in_frame(3, 0);
    let slowest = play.frame_times().slowest_recent().unwrap();
    assert_eq!((slowest.number, slowest.ticks), (3, 1));
    let (name, ms) = slowest.slowest_systems[0].as_ref().unwrap();
    assert_eq!(&**name, "stall");
    assert!(*ms >= STALL_MS);
    assert!(slowest.stage_ms(SystemStage::PostPhysics) >= STALL_MS);
    assert!(slowest.wall_ms >= STALL_MS);

    let told = play.inspect_performance(1);
    let frame = told.get("SlowestRecentFrame");
    assert_eq!(frame.get("Frame").as_u64(), Some(3));
    assert_eq!(
        frame.get("SlowestSystems").at(0).get("Name").as_str(),
        Some("stall")
    );
    assert!(number(frame.get("StagesMs").get("PostPhysics")) >= STALL_MS);
    let wall = told.get("FrameWallTimeMs");
    assert_eq!(wall.get("RecentFrames").as_u64(), Some(6));
    assert!(number(wall.get("RecentP99Ms")) >= STALL_MS);
    assert!((number(wall.get("LongFrameThresholdMs")) - 25.0).abs() < 1.0e-9);
    assert!(number(wall.get("LongFrames")) >= 1.0);
    assert!(number(told.get("Ticks").get("MaxTickMs")) >= STALL_MS);
    assert!(number(told.get("CpuStagesMs").get("PostPhysics").get("MaxMs")) >= STALL_MS);
    assert!(number(told.get("Memory").get("ProcessMb")) > 1.0);

    let systems = told.get("SystemsMs").elements();
    assert_eq!(systems.len(), 1);
    assert_eq!(systems[0].get("Name").as_str(), Some("stall"));
    assert_eq!(systems[0].get("Stage").as_str(), Some("PostPhysics"));
    assert_eq!(systems[0].get("Runs").as_u64(), Some(6));
    let total = number(systems[0].get("TotalMs"));
    assert!(total >= number(systems[0].get("MaxMs")));
    assert!((number(systems[0].get("AvgMs")) - total / 6.0).abs() < 1.0e-9);

    let totals: Vec<f64> = play
        .systems_by_total_time()
        .iter()
        .map(|(_, timing)| timing.total_ms)
        .collect();
    assert!(totals.len() > 1);
    assert!(totals.is_sorted_by(|first, second| first >= second));
}

#[test]
fn measuring_starts_again_after_a_reset() {
    let mut play = play_with_a_stall_in_frame(3, 0);
    play.reset_time_peaks();
    let told = play.inspect_performance(5);
    assert_eq!(
        told.get("FrameWallTimeMs").get("RecentFrames").as_u64(),
        Some(0)
    );
    assert!(told.get("SlowestRecentFrame").is_null());
    assert!(number(told.get("Ticks").get("MaxTickMs")) < STALL_MS);

    play.frames(2);
    assert_eq!(play.frame_times().recent().len(), 2);
}

#[test]
fn the_first_frames_are_left_out_on_request() {
    let play = play_with_a_stall_in_frame(1, 2);
    let times = play.frame_times();
    assert_eq!((times.frames.count, times.ticks.count), (4, 4));
    assert_eq!(times.recent().next().unwrap().number, 3);
    assert!(times.frames.max_ms < STALL_MS);
}
