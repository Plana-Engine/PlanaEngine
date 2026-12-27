use std::time::Duration;

use plana_runtime::frame_times::{FrameHistory, FrameSample};
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::params::Res;

use crate::arena::Play;

/// Far longer than anything else in a few frames without a window, even on a busy machine.
const STALL_MS: f64 = 300.0;

fn sample(frame: u64, ms: f64) -> FrameSample {
    FrameSample {
        frame,
        ms,
        ..FrameSample::default()
    }
}

#[test]
fn the_history_keeps_the_newest_frames_and_knows_the_slowest() {
    let mut history = FrameHistory::default();
    assert!(history.slowest().is_none());
    assert_eq!(history.percentile_ms(0.99), 0.0);

    for frame in 1..=100 {
        history.add(sample(frame, frame as f64));
    }
    assert_eq!(history.samples().len(), 100);
    for (fraction, ms) in [(0.0, 1.0), (0.5, 50.0), (0.95, 95.0), (1.0, 100.0)] {
        assert_eq!(history.percentile_ms(fraction), ms);
    }
    assert_eq!(history.slowest().unwrap().frame, 100);

    let newest = 100 + FrameHistory::CAPACITY as u64;
    for frame in 101..=newest {
        history.add(sample(frame, 1.0));
    }
    let kept = history.samples();
    assert_eq!(kept.len(), FrameHistory::CAPACITY);
    assert_eq!(kept.front().unwrap().frame, 101);
    assert_eq!(kept.back().unwrap().frame, newest);
    assert_eq!(history.slowest().unwrap().frame, 101);
}

/// Stalls once, in this frame.
fn play_with_stall(stalled_frame: u64, warmup_frames: u64) -> Play {
    let mut play = Play::with(|config| config.timing_warmup_frames = warmup_frames);
    play.systems()
        .add(SystemStage::PostPhysics, move |time: Res<FixedTime>| {
            if time.tick + 1 == stalled_frame {
                std::thread::sleep(Duration::from_secs_f64(STALL_MS / 1000.0));
            }
        })
        .named("test.stall");
    play.frames(6);
    play
}

#[test]
fn the_slowest_frame_names_the_system_that_made_it_slow() {
    let mut play = play_with_stall(3, 0);
    let slowest = play.frame_times().history.slowest().unwrap();
    assert_eq!((slowest.frame, slowest.ticks), (3, 1));
    assert_eq!(slowest.slowest_systems[0].name, "test.stall");
    assert!(slowest.stage_ms[SystemStage::PostPhysics as usize] >= STALL_MS);
    let times: Vec<f64> = slowest
        .slowest_systems
        .iter()
        .map(|system| system.ms)
        .collect();
    assert!(times.len() == 5 && times.is_sorted_by(|a, b| a >= b));

    let snapshot = play.performance_snapshot(Some(1));
    let frames = snapshot.get("FrameWallTimeMs");
    assert_eq!(frames.get("RecentFrames").as_u64(), Some(6));
    assert!(frames.get("RecentP99Ms").as_f64().unwrap() >= STALL_MS);
    assert!(frames.get("LongFrames").as_u64().unwrap() >= 1);
    assert_eq!(
        snapshot.get("SlowestRecentFrame").get("Frame").as_u64(),
        Some(3)
    );
    let systems = snapshot.get("SystemsMs").elements();
    assert_eq!(systems.len(), 1);
    assert_eq!(systems[0].str_or("Name", ""), "test.stall");
    assert_eq!(systems[0].str_or("Stage", ""), "PostPhysics");
    assert_eq!(systems[0].get("Runs").as_u64(), Some(6));
    let every_system = play.performance_snapshot(None);
    assert!(every_system.get("SystemsMs").elements().len() > 5);

    play.reset_performance_peaks();
    let after = play.performance_snapshot(Some(1));
    assert!(after.get("SlowestRecentFrame").is_null());
    assert!(play.frame_times().stage(SystemStage::PostPhysics).max_ms < STALL_MS);
    assert!(play.frame_times().frames.max_ms < STALL_MS);
}

#[test]
fn warmup_frames_are_played_but_not_timed() {
    let play = play_with_stall(1, 1);
    let times = play.frame_times();
    assert_eq!((play.stats().frames, play.tick()), (6, 6));
    assert_eq!((times.frames.count, times.ticks.count), (5, 5));
    let stall = times.stage(SystemStage::PostPhysics);
    assert!(stall.max_ms < STALL_MS && times.frames.max_ms < STALL_MS);
    assert!((stall.average_ms() - stall.total_ms / 5.0).abs() < 1.0e-9);

    let stalled = play_with_stall(1, 0);
    assert_eq!(stalled.frame_times().frames.count, 6);
    assert!(stalled.frame_times().frames.max_ms >= STALL_MS);
}
