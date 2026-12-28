use plana_core::game_timer::GameTimer;
use plana_core::json_object;
use plana_core::reflect::{FieldFilter, Reflect};

#[test]
fn a_one_shot_timer_ends_on_the_tick_that_reaches_its_duration_and_stays_ended() {
    let mut timer = GameTimer::once(2.0);
    assert!(!timer.tick(1.0) && !timer.is_finished());
    assert!(timer.tick(1.0) && timer.is_finished());
    assert_eq!(timer.elapsed_sec, 2.0);
    assert!(!timer.tick(1.0));
    assert_eq!(timer.elapsed_sec, 2.0);
    timer.reset();
    assert!(!timer.is_finished() && timer.elapsed_sec == 0.0);
    assert!(timer.tick(2.5));
    assert_eq!(timer.elapsed_sec, 2.0);
}

#[test]
fn a_timer_of_no_length_is_refused_because_no_tick_would_end_it() {
    assert!(
        GameTimer::default()
            .patch(&json_object! { "duration_sec": 0.0 }, FieldFilter::Saved)
            .is_err()
    );
}

#[test]
fn a_repeating_timer_ends_once_per_run_and_keeps_the_time_past_each_end() {
    let mut timer = GameTimer::repeating(1.0);
    assert!(!timer.tick(0.75) && timer.tick(0.5));
    assert!(timer.elapsed_sec == 0.25 && !timer.is_finished());
    assert!(!timer.tick(0.5) && timer.tick(0.25));
    assert_eq!(timer.elapsed_sec, 0.0);
}

#[derive(Clone, Debug, Reflect)]
struct Restart {
    timer: GameTimer,
}

#[test]
fn files_keep_the_settings_of_a_timer_and_a_snapshot_its_count_too() {
    let restart = Restart {
        timer: GameTimer {
            elapsed_sec: 1.5,
            ..GameTimer::once(8.0)
        },
    };
    let saved = json_object! { "timer": json_object! { "duration_sec": 8.0, "repeating": false } };
    assert_eq!(Reflect::to_json(&restart, FieldFilter::Saved), saved);
    let mut restored = Restart::default();
    restored
        .patch(
            &Reflect::to_json(&restart, FieldFilter::All),
            FieldFilter::All,
        )
        .unwrap();
    assert_eq!(restored.timer, restart.timer);
}
