use plana_core::pacing::{DEFAULT_TICK_HZ, FixedStepper, FramePacer};

const TICK: f64 = 1.0 / DEFAULT_TICK_HZ as f64;

struct Run {
    min_ticks: u32,
    max_ticks: u32,
    /// Frames whose tick count differs from the frame before.
    uneven_frames: u32,
    min_step_sec: f64,
    max_step_sec: f64,
    /// How far the game's time ends from the measured one.
    drift_sec: f64,
}

fn run(pattern: &[f64], frames: usize, warmup: usize) -> Run {
    let mut pacer = FramePacer::new(TICK);
    let mut stepper = FixedStepper::new(TICK, FixedStepper::MAX_TICKS_PER_FRAME);
    let mut run = Run {
        min_ticks: u32::MAX,
        max_ticks: 0,
        uneven_frames: 0,
        min_step_sec: f64::MAX,
        max_step_sec: 0.0,
        drift_sec: 0.0,
    };
    let (mut last_ticks, mut last_drawn_sec) = (0, 0.0);
    for (frame, &measured) in pattern.iter().cycle().take(frames).enumerate() {
        let advanced = pacer.advance(measured);
        let steps = stepper.advance(advanced);
        let drawn_sec = (stepper.total_ticks() as f64 + steps.alpha) * TICK;
        run.drift_sec += advanced - measured;
        if frame >= warmup {
            run.min_ticks = run.min_ticks.min(steps.ticks);
            run.max_ticks = run.max_ticks.max(steps.ticks);
            run.uneven_frames += u32::from(steps.ticks != last_ticks);
            run.min_step_sec = run.min_step_sec.min(drawn_sec - last_drawn_sec);
            run.max_step_sec = run.max_step_sec.max(drawn_sec - last_drawn_sec);
        }
        (last_ticks, last_drawn_sec) = (steps.ticks, drawn_sec);
    }
    run
}

#[test]
fn the_pace_stays_even_when_vsync_blocks_in_bursts() {
    let every_second = run(&[0.0062, 0.02713], 1200, 60);
    assert_eq!((every_second.min_ticks, every_second.max_ticks), (1, 1));
    assert!(every_second.drift_sec.abs() < TICK * 2.0);
    for pattern in [&[0.001, 0.001, 0.048][..], &[0.0062, 0.02713]] {
        let run = run(pattern, 3000, 200);
        assert!(
            run.min_step_sec > TICK * 0.9 && run.max_step_sec < TICK * 1.1,
            "{pattern:?}"
        );
    }
}

#[test]
fn a_59_94_hz_screen_follows_real_time_with_rare_whole_tick_corrections() {
    let run = run(&[1001.0 / 60000.0], 6000, 60);
    assert!(run.min_ticks == 1 && run.max_ticks <= 2);
    // About one more tick per 1000 frames: two changes each.
    assert!(run.uneven_frames <= 14, "{}", run.uneven_frames);
    assert!(run.drift_sec.abs() < TICK * 2.0);
}

#[test]
fn other_refresh_rates_keep_real_time() {
    let fast = run(&[0.003, 2.0 / 144.0 - 0.003], 3000, 60);
    assert!(fast.max_ticks <= 1 && fast.drift_sec.abs() < TICK * 2.0);
    let slow = run(&[1.0 / 30.0], 600, 60);
    assert_eq!((slow.min_ticks, slow.max_ticks), (2, 2));
}

#[test]
fn a_hitch_is_caught_up_at_once() {
    let mut pacer = FramePacer::new(TICK);
    (0..60).for_each(|_| _ = pacer.advance(TICK));
    assert!(pacer.advance(0.25) > 0.25 - TICK);
    assert!((pacer.advance(TICK) - TICK).abs() < 1e-9);
}

#[test]
fn a_steady_rate_near_the_tick_rate_draws_even_steps() {
    for rate_hz in [56.0, 60.0, 62.0, 65.0, 66.0, 72.0, 144.0] {
        let frame_sec = 1.0 / rate_hz;
        let run = run(&[frame_sec], 3000, 200);
        let shares = (run.min_step_sec / frame_sec, run.max_step_sec / frame_sec);
        assert!(
            shares.0 > 0.9 && shares.1 < 1.1,
            "{rate_hz} Hz: drawn steps of {shares:?} frames"
        );
        assert!(run.drift_sec.abs() < TICK * 2.0);
    }
}

#[test]
fn a_stepper_gives_up_time_that_would_need_too_many_ticks() {
    let mut stepper = FixedStepper::new(TICK, 4);
    let first = stepper.advance(TICK / 2.0);
    assert!(first.ticks == 0 && (first.alpha - 0.5).abs() < 1e-6);
    let second = stepper.advance(TICK / 2.0);
    assert!(second.ticks == 1 && second.alpha < 1e-6 && second.dropped_sec == 0.0);
    let third = stepper.advance(1.0);
    assert_eq!((third.ticks, stepper.total_ticks()), (4, 5));
    assert!((third.dropped_sec - (1.0 - 4.0 * TICK)).abs() < 1e-9);
}
