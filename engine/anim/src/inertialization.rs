//! Springs that settle without swinging past their goal, the same at every step length.

use std::f32::consts::LN_2;
use std::ops::{Add, Mul, Sub};

pub trait SpringValue:
    Copy + Add<Output = Self> + Sub<Output = Self> + Mul<f32, Output = Self>
{
}
impl<T: Copy + Add<Output = T> + Sub<Output = T> + Mul<f32, Output = T>> SpringValue for T {}

pub fn half_life_to_damping(half_life_sec: f32) -> f32 {
    4.0 * LN_2 / (half_life_sec.max(0.0) + 1e-5)
}

/// Moves an offset toward zero.
pub fn decay_spring<T: SpringValue>(
    offset: &mut T,
    velocity: &mut T,
    half_life_sec: f32,
    delta_sec: f32,
) {
    if delta_sec <= 0.0 {
        return;
    }
    let half_damping = half_life_to_damping(half_life_sec) * 0.5;
    let push = *velocity + *offset * half_damping;
    let decay = (-half_damping * delta_sec).exp();
    *offset = (*offset + push * delta_sec) * decay;
    *velocity = (*velocity - push * (half_damping * delta_sec)) * decay;
}

/// Moves a value toward its goal.
pub fn damp_spring<T: SpringValue>(
    value: &mut T,
    velocity: &mut T,
    goal: T,
    half_life_sec: f32,
    delta_sec: f32,
) {
    let mut offset = *value - goal;
    decay_spring(&mut offset, velocity, half_life_sec, delta_sec);
    *value = goal + offset;
}
