//! How a character's velocity and facing follow what it is asked to do. Directions are (x, z).

use std::f32::consts::PI;

use crate::math::Vec2;

const NO_MOTION_MPS: f32 = 1e-4;
const SMALLEST_SWING_RAD: f32 = 0.01;

/// Asked to turn by less than this, a moving character swings its velocity around. Above it, it brakes and reverses.
pub const REVERSE_TURN_RAD: f32 = 1.75;

#[derive(Clone, Copy, Debug, Default)]
pub struct GroundMoveLimits {
    pub acceleration_mps2: f32,
    /// Above 0, the mover reaches any asked speed in this time and `acceleration_mps2` is not used.
    pub full_speed_sec: f32,
    pub deceleration_mps2: f32,
    pub turn_rate_rad_per_sec: f32,
    pub turn_friction_per_sec: f32,
    pub face_before_accelerating: bool,
}

impl GroundMoveLimits {
    /// The same limits where `time_scale` seconds pass in one, and `1 / length_scale` meters lie in one.
    pub fn scaled(&self, time_scale: f32, length_scale: f32) -> Self {
        let acceleration = 1.0 / (length_scale * time_scale * time_scale);
        Self {
            acceleration_mps2: self.acceleration_mps2 * acceleration,
            full_speed_sec: self.full_speed_sec * time_scale,
            deceleration_mps2: self.deceleration_mps2 * acceleration,
            turn_rate_rad_per_sec: self.turn_rate_rad_per_sec / time_scale,
            turn_friction_per_sec: self.turn_friction_per_sec / time_scale,
            ..*self
        }
    }
}

/// The angle that turns `from` toward `to` the short way; positive turns the same way as +yaw.
fn turn_between_rad(from: Vec2, to: Vec2) -> f32 {
    (from.y * to.x - from.x * to.y).atan2(from.dot(to))
}

fn turned_by(direction: Vec2, turn_rad: f32) -> Vec2 {
    let (sin, cos) = turn_rad.sin_cos();
    Vec2::new(
        direction.x * cos + direction.y * sin,
        -direction.x * sin + direction.y * cos,
    )
}

fn moved_toward(current: Vec2, target: Vec2, max_step: f32) -> Vec2 {
    let remaining = target - current;
    let distance = remaining.length();
    if distance <= max_step || distance <= 1e-5 {
        target
    } else {
        current + remaining / distance * max_step
    }
}

/// `desired` and `velocity` in meters per second.
pub fn step_ground_velocity(
    velocity: Vec2,
    mut desired: Vec2,
    facing: Vec2,
    has_input: bool,
    limits: &GroundMoveLimits,
    delta_sec: f32,
) -> Vec2 {
    let acceleration = if limits.full_speed_sec > 0.0 {
        desired.length() / limits.full_speed_sec
    } else {
        limits.acceleration_mps2
    };
    if limits.face_before_accelerating && has_input && desired.length() > NO_MOTION_MPS {
        desired = desired * facing.dot(desired.normalize()).clamp(0.0, 1.0);
    }
    let (desired_speed, speed) = (desired.length(), velocity.length());
    let slowing_down = !has_input || (desired_speed < speed && desired.dot(velocity) > 0.0);
    let speed_step = if slowing_down {
        limits.deceleration_mps2
    } else {
        acceleration
    } * delta_sec;

    let can_swing = limits.turn_friction_per_sec > 0.0
        && limits.turn_rate_rad_per_sec > 0.0
        && desired_speed > NO_MOTION_MPS
        && speed > NO_MOTION_MPS;
    let turn_rad = if can_swing {
        turn_between_rad(velocity, desired)
    } else {
        0.0
    };
    if turn_rad.abs() > SMALLEST_SWING_RAD && turn_rad.abs() < REVERSE_TURN_RAD {
        let max_turn_step = limits.turn_rate_rad_per_sec * delta_sec;
        let turn_step = (turn_rad * (limits.turn_friction_per_sec * delta_sec).min(1.0))
            .clamp(-max_turn_step, max_turn_step);
        let next_speed = speed + (desired_speed - speed).clamp(-speed_step, speed_step);
        return turned_by(velocity, turn_step) * (next_speed / speed);
    }
    moved_toward(velocity, desired, speed_step)
}

pub fn facing_turn_step_rad(remaining_rad: f32, turn_rate_rad_per_sec: f32, delta_sec: f32) -> f32 {
    let max_step = turn_rate_rad_per_sec * delta_sec;
    // Turns at full rate until 60 degrees remain, then slows down with the angle that remains.
    let ease_fraction = (3.0 * max_step / PI).min(1.0);
    (remaining_rad * ease_fraction).clamp(-max_step, max_step)
}
