//! What the engine tells about where the time goes.

use std::cell::Cell;
use std::thread::sleep;
use std::time::Duration;

use plana_core::json::Json;
use plana_core::sections;
use plana_world::system::SystemStage;
use plana_world::world::World;

use crate::arena::Play;

const STALL: Duration = Duration::from_millis(500);
const STALL_MS: f64 = 500.0;

/// Stalls far longer than anything else takes, so that a slow machine measures the same order.
fn play_with_a_stall_in_frame(stalled: u64) -> Play {
    let mut play = Play::new();
    play.ask_for_details();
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
    let play = play_with_a_stall_in_frame(3);
    let slowest = play.frame_times().slowest_recent().unwrap();
    assert_eq!((slowest.number, slowest.ticks), (3, 1));
    let (name, ms) = slowest.slowest_systems[0].as_ref().unwrap();
    assert_eq!(&**name, "stall");
    assert!(*ms >= STALL_MS);
    assert!(slowest.stage_ms(SystemStage::PostPhysics) >= STALL_MS);
    assert!(slowest.wall_ms >= STALL_MS);

    let told = play.inspect_performance(1);
    let frame = &told["slowest_recent_frame"];
    assert_eq!(frame["frame"].as_u64(), Some(3));
    assert_eq!(frame["slowest_systems"][0]["name"].as_str(), Some("stall"));
    assert!(number(&frame["stages_ms"]["PostPhysics"]) >= STALL_MS);
    let wall = &told["frame_wall_time_ms"];
    assert_eq!(wall["recent_frames"].as_u64(), Some(6));
    assert!(number(&wall["recent_p99_ms"]) >= STALL_MS);
    assert!((number(&wall["long_frame_threshold_ms"]) - 25.0).abs() < 1.0e-9);
    assert!(number(&wall["long_frames"]) >= 1.0);
    assert!(number(&told["ticks"]["max_tick_ms"]) >= STALL_MS);
    assert!(number(&told["cpu_stages_ms"]["PostPhysics"]["max_ms"]) >= STALL_MS);
    assert!(number(&told["memory"]["process_mb"]) > 1.0);

    let systems = told["systems_ms"].elements();
    assert_eq!(systems.len(), 1);
    assert_eq!(systems[0]["name"].as_str(), Some("stall"));
    assert_eq!(systems[0]["stage"].as_str(), Some("PostPhysics"));
    assert_eq!(systems[0]["runs"].as_u64(), Some(6));
    let total = number(&systems[0]["total_ms"]);
    assert!(total >= number(&systems[0]["max_ms"]));
    assert!((number(&systems[0]["avg_ms"]) - total / 6.0).abs() < 1.0e-9);

    let totals: Vec<f64> = play
        .systems_by_total_time()
        .iter()
        .map(|(_, timing)| timing.total_ms)
        .collect();
    assert!(totals.len() > 1);
    assert!(totals.is_sorted_by(|first, second| first >= second));
}

#[test]
fn details_are_measured_only_once_somebody_asked() {
    let mut play = Play::new();
    play.frames(3);
    let slowest = play.frame_times().slowest_recent().unwrap();
    assert!(slowest.wall_ms > 0.0 && slowest.slowest_systems[0].is_none());
    let told = play.inspect_performance(5);
    assert_eq!(
        told["frame_wall_time_ms"]["recent_frames"].as_u64(),
        Some(3)
    );
    assert!(told["slowest_recent_frame"]["stages_ms"].is_null());
    assert!(told["systems_ms"].is_null() && told["missing"].as_str().is_some());

    play.frames(2);
    let told = play.inspect_performance(5);
    let wall = &told["frame_wall_time_ms"];
    assert_eq!(wall["recent_frames"].as_u64(), Some(2), "only with details");
    assert_eq!(told["systems_ms"].elements().len(), 5);
    assert!(told["missing"].is_null());
    assert!(!told["slowest_recent_frame"]["stages_ms"].is_null());
}

#[test]
fn measuring_starts_again_after_a_reset() {
    let mut play = play_with_a_stall_in_frame(3);
    play.reset_time_peaks();
    let told = play.inspect_performance(5);
    assert_eq!(
        told["frame_wall_time_ms"]["recent_frames"].as_u64(),
        Some(0)
    );
    assert!(told["slowest_recent_frame"].is_null());
    assert!(number(&told["ticks"]["max_tick_ms"]) < STALL_MS);

    play.frames(2);
    assert_eq!(play.frame_times().recent().len(), 2);
}

#[test]
fn worker_threads_tell_how_busy_they_are() {
    let mut play = Play::new();
    rayon::broadcast(|_| ());
    play.reset_time_peaks();
    let busy = |play: &Play| {
        let told = play.inspect_performance(5);
        let pools = told["worker_threads"].elements();
        let frame = pools.iter().find(|it| it["pool"].as_str() == Some("frame"));
        assert!(number(&frame.unwrap()["threads"]) >= 1.0);
        number(&frame.unwrap()["busy_percent"])
    };
    rayon::broadcast(|_| sections::time("test.stall", || sleep(STALL)));
    let asleep = busy(&play);
    assert!(asleep < 50.0, "{asleep}");
    play.reset_time_peaks();
    rayon::broadcast(|_| {
        let start = std::time::Instant::now();
        while start.elapsed() < STALL {}
    });
    let at_work = busy(&play);
    assert!(at_work > asleep, "{at_work}");
}

#[test]
fn a_slow_step_of_engine_code_is_named_in_the_slowest_frame() {
    let mut play = Play::new();
    play.ask_for_details();
    let runs = Cell::new(0);
    play.systems()
        .add(SystemStage::PostPhysics, move |_: &mut World| {
            runs.set(runs.get() + 1);
            sections::time("test.outer", || {
                if runs.get() == 2 {
                    sleep(Duration::from_millis(1));
                }
                if runs.get() == 3 {
                    sections::time("test.stall", || sleep(STALL));
                }
            });
        })
        .named("steps");
    play.frames(6);

    let told = play.inspect_performance(usize::MAX);
    let frame = &told["slowest_recent_frame"];
    assert_eq!(frame["frame"].as_u64(), Some(3));
    let sections = frame["sections"].elements();
    assert_eq!(sections[0]["name"].as_str(), Some("test.outer"));
    assert!(sections[0]["within"].is_null());
    assert_eq!(sections[1]["name"].as_str(), Some("test.stall"));
    assert_eq!(sections[1]["within"].as_str(), Some("test.outer"));
    assert!(number(&sections[1]["ms"]) >= STALL_MS);
    assert!(number(&sections[0]["ran_ms"]) < STALL_MS, "it slept");
    assert!(sections[1]["ran_ms"].is_null(), "it was never long before");
    let quick = play.frame_times().recent().last().unwrap();
    assert!(quick.sections.iter().all(|it| it.name != "test.outer"));

    let totals = told["sections_ms"].elements();
    let total = |name| totals.iter().find(|it| it["name"].as_str() == Some(name));
    let (outer, stall) = (total("test.outer").unwrap(), total("test.stall").unwrap());
    assert_eq!(outer["frames"].as_u64(), Some(6));
    assert_eq!(stall["frames"].as_u64(), Some(1));
    assert!(number(&stall["max_ms"]) >= STALL_MS);

    play.reset_time_peaks();
    play.frames(1);
    let told = play.inspect_performance(usize::MAX);
    let stall = (told["sections_ms"].elements().iter())
        .find(|it| it["name"].as_str() == Some("test.outer"));
    assert!(number(&stall.unwrap()["max_ms"]) < STALL_MS);
}

#[test]
fn the_answer_tells_who_holds_the_process_memory() {
    let play = Play::new();
    let mut told = play.inspect_performance(3);
    for _ in 0..600 {
        if told["memory"]["heap"].is_null() {
            sleep(Duration::from_millis(100));
            told = play.inspect_performance(3);
        }
    }
    let heap = &told["memory"]["heap"];
    assert!(number(&heap["mb"]) > 0.0);
    let parts = heap["parts"].elements().iter();
    let sum: f64 = parts.map(|part| number(&part["mb"])).sum();
    assert!((sum - number(&heap["mb"])).abs() < 1.0);
    assert_ne!(heap["largest"].elements().len(), 0);
}
