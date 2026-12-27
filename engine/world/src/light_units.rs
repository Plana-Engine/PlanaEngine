use std::f32::consts::PI;

use plana_core::angle::{Degrees, Radians};

pub const SUNNY_DAY_EV100: f32 = 14.5;

pub fn exposure_from_ev100(ev100: f32) -> f32 {
    1.0 / (1.2 * ev100.exp2())
}

/// Weight 1 is the camera's exposure; 0 always looks as bright as it does on a sunny day.
pub fn weighted_exposure(exposure: f32, weight: f32) -> f32 {
    exposure * (exposure_from_ev100(SUNNY_DAY_EV100) / exposure).powf(1.0 - weight)
}

pub fn candela_from_lumens(lumens: f32) -> f32 {
    lumens / (4.0 * PI)
}

/// Luminance of a surface that sends its light evenly, like paper, from its whole area.
pub fn nits_from_lumens(lumens: f32, area_m2: f32) -> f32 {
    lumens / (PI * area_m2)
}

pub fn spot_lumens_from_fixture_lumens(fixture_lumens: f32, outer_half_angle: Degrees) -> f32 {
    let half_angle = Radians::from(Degrees(outer_half_angle.0.clamp(0.5, 89.0)));
    2.0 * fixture_lumens / (1.0 - half_angle.0.cos())
}
