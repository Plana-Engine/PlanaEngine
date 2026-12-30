//! A mage shoots an arcane bolt that breaks a statue, filmed in shots.

pub mod caster_acting;
pub mod film_shots;
pub mod spell_cast;
pub mod timed_effects;

use std::f32::consts::TAU;

use plana_core::math::{FloatExt, Vec3};

/// 0 below 0, 1 above 1 and an eased curve between.
fn smooth_ramp(value: f32) -> f32 {
    value.smoothstep(0.0, 1.0)
}

/// A repeatable, uneven swing between about -1 and 1 on each axis: wind, a hand-held camera, a jolt.
fn wobble(time_sec: f32, speed_hz: f32) -> Vec3 {
    let phase = time_sec * speed_hz * TAU;
    Vec3::new(
        phase.sin() + 0.5 * (phase * 2.3 + 1.0).sin(),
        (phase * 1.13 + 2.0).sin() + 0.5 * (phase * 2.7 + 0.4).sin(),
        (phase * 0.91 + 4.0).sin() + 0.5 * (phase * 2.1 + 3.0).sin(),
    ) / 1.5
}
