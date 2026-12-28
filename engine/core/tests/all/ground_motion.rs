use std::f32::consts::{FRAC_1_SQRT_2, FRAC_PI_2, PI};

use plana_core::ground_motion::{GroundMoveLimits, facing_turn_step_rad, step_ground_velocity};
use plana_core::math::Vec2;

use crate::assert_near;

const TICK_SEC: f32 = 1.0 / 60.0;
const AHEAD: Vec2 = Vec2::new(0.0, 1.0);
const WALKER: GroundMoveLimits = GroundMoveLimits {
    acceleration_mps2: 3.5,
    full_speed_sec: 0.0,
    deceleration_mps2: 2.0,
    turn_rate_rad_per_sec: PI,
    turn_friction_per_sec: 20.0,
    face_before_accelerating: false,
};

fn step(velocity: Vec2, desired: Vec2, limits: &GroundMoveLimits) -> Vec2 {
    step_ground_velocity(velocity, desired, AHEAD, true, limits, TICK_SEC)
}

#[test]
fn a_swung_velocity_keeps_its_speed_and_never_turns_faster_than_the_body() {
    let mut velocity = AHEAD * 1.5;
    let mut heading = 0.0;
    for _ in 0..40 {
        velocity = step(velocity, Vec2::new(1.5, 0.0), &WALKER);
        let next_heading = velocity.x.atan2(velocity.y);
        assert!((next_heading - heading).abs() <= PI * TICK_SEC + 1e-5);
        assert_near(velocity.length(), 1.5, 1e-4);
        heading = next_heading;
    }
    assert_near(heading, FRAC_PI_2, 0.02);
}

#[test]
fn easing_off_and_stopping_use_the_deceleration_and_reversing_the_acceleration() {
    let sprint = AHEAD * 2.5;
    let slowed = 2.5 - WALKER.deceleration_mps2 * TICK_SEC;
    let gained = WALKER.acceleration_mps2 * TICK_SEC;
    assert_near(step(sprint, AHEAD * 1.25, &WALKER).y, slowed, 1e-5);
    let stopping = step_ground_velocity(sprint, Vec2::ZERO, AHEAD, false, &WALKER, TICK_SEC);
    assert_near(stopping.y, slowed, 1e-5);
    let reversed = step(sprint, AHEAD * -2.5, &WALKER);
    assert_near(reversed.x, 0.0, 1e-6);
    assert_near(reversed.y, 2.5 - gained, 1e-5);
    assert_near(step(AHEAD, sprint, &WALKER).y, 1.0 + gained, 1e-5);
}

#[test]
fn without_turn_friction_the_acceleration_alone_bends_the_velocity() {
    let limits = GroundMoveLimits {
        turn_friction_per_sec: 0.0,
        ..WALKER
    };
    let next = step(AHEAD * 1.5, Vec2::new(1.5, 0.0), &limits);
    let part = limits.acceleration_mps2 * TICK_SEC * FRAC_1_SQRT_2;
    assert_near(next.x, part, 1e-6);
    assert_near(next.y, 1.5 - part, 1e-6);
}

#[test]
fn a_time_to_full_speed_takes_as_long_to_walk_as_to_run() {
    let limits = GroundMoveLimits {
        full_speed_sec: 0.5,
        ..WALKER
    };
    for speed_mps in [1.25, 3.2] {
        let velocity = (0..15).fold(Vec2::ZERO, |velocity, _| {
            step(velocity, AHEAD * speed_mps, &limits)
        });
        assert_near(velocity.length(), speed_mps * 0.5, 1e-5);
    }
}

#[test]
fn facing_eases_toward_the_target_and_never_faster_than_the_turn_rate() {
    assert_near(facing_turn_step_rad(2.0, PI, TICK_SEC), PI * TICK_SEC, 1e-6);
    assert_near(
        facing_turn_step_rad(-2.0, PI, TICK_SEC),
        -PI * TICK_SEC,
        1e-6,
    );
    let near = facing_turn_step_rad(0.02, PI, TICK_SEC);
    assert!(near > 0.0 && near < 0.02);
}

#[test]
fn facing_before_accelerating_turns_a_start_behind_the_character_into_a_pivot() {
    let limits = GroundMoveLimits {
        face_before_accelerating: true,
        ..WALKER
    };
    let behind = AHEAD * -1.25;
    let start =
        |facing| step_ground_velocity(Vec2::ZERO, behind, facing, true, &limits, TICK_SEC).length();
    assert_eq!(start(AHEAD), 0.0);
    assert!(start(Vec2::new(1.0, 0.0)) < 1e-6);
    assert_near(
        start(AHEAD * -1.0),
        limits.acceleration_mps2 * TICK_SEC,
        1e-5,
    );
    assert!(step(AHEAD * 1.25, behind, &limits).y < 1.25);
}

#[test]
fn scaled_limits_move_the_same_way_in_another_time_and_size() {
    const TIME: f32 = 1.25;
    const LENGTH: f32 = 1.6;
    let speed = 1.0 / (TIME * LENGTH);
    let (start, desired) = (AHEAD * 2.0, Vec2::new(3.0, 1.0));
    for full_speed_sec in [0.0, 0.9] {
        let limits = GroundMoveLimits {
            full_speed_sec,
            ..WALKER
        };
        let expected = step(start, desired, &limits) * speed;
        let scaled = limits.scaled(TIME, LENGTH);
        let shown = step_ground_velocity(
            start * speed,
            desired * speed,
            AHEAD,
            true,
            &scaled,
            TICK_SEC * TIME,
        );
        assert_near(shown.x, expected.x, 1e-5);
        assert_near(shown.y, expected.y, 1e-5);
        let turn_rad = |limits: &GroundMoveLimits, sec| {
            facing_turn_step_rad(2.0, limits.turn_rate_rad_per_sec, sec)
        };
        assert_near(
            turn_rad(&scaled, TICK_SEC * TIME),
            turn_rad(&limits, TICK_SEC),
            1e-5,
        );
    }
}
