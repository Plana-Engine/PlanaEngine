//! The light that comes through the air, as SkyAtmosphere.slang has it.

use plana_core::math::{Vec3, clamp, max, smoothstep};

use crate::settings::SkyAtmosphereSettings;

const GROUND_RADIUS_KM: f32 = 6360.0;
const ATMOSPHERE_RADIUS_KM: f32 = 6460.0;
const RAYLEIGH_SCATTERING_PER_KM: Vec3 = Vec3::new(0.007_246, 0.013_763, 0.032_528);
const RAYLEIGH_HEIGHT_KM: f32 = 8.0;
const MIE_EXTINCTION_PER_KM: f32 = 0.004_44;
const MIE_HEIGHT_KM: f32 = 1.2;
const OZONE_ABSORPTION_PER_KM: Vec3 = Vec3::new(0.002_452, 0.001_787, 0.0);
const OZONE_CENTER_KM: f32 = 25.0;
const OZONE_HALF_WIDTH_KM: f32 = 15.0;

/// The sine of half the angle that the disc of the sun or the moon covers.
const LIGHT_DISC_RADIUS: f32 = 0.004_65;

fn extinction_per_km(height_km: f32, haze_scale: f32) -> Vec3 {
    let haze = haze_scale * (-height_km / MIE_HEIGHT_KM).exp();
    let ozone = max(
        0.0,
        1.0 - (height_km - OZONE_CENTER_KM).abs() / OZONE_HALF_WIDTH_KM,
    );
    RAYLEIGH_SCATTERING_PER_KM * (-height_km / RAYLEIGH_HEIGHT_KM).exp()
        + Vec3::splat(MIE_EXTINCTION_PER_KM * haze)
        + OZONE_ABSORPTION_PER_KM * ozone
}

/// The distance from the planet's center to a place in the world.
pub fn radius_km_at(atmosphere: &SkyAtmosphereSettings, world_height_m: f64) -> f32 {
    const LOWEST_HEIGHT_KM: f32 = 0.002;
    let height_km = ((world_height_m + f64::from(atmosphere.ground_height_m)) * 0.001) as f32;
    let highest_km = ATMOSPHERE_RADIUS_KM - GROUND_RADIUS_KM - 1.0;
    GROUND_RADIUS_KM + clamp(height_km, LOWEST_HEIGHT_KM, highest_km)
}

/// The share of the sun's or the moon's light that reaches a place through the air. It fades to 0 while the disc sets.
pub fn light_through_atmosphere(haze_scale: f32, radius_km: f32, cos_light_zenith: f32) -> Vec3 {
    const STEP_COUNT: u32 = 40;
    let sin_horizon = (GROUND_RADIUS_KM / radius_km).min(1.0);
    let cos_horizon = -(1.0 - sin_horizon * sin_horizon).sqrt();
    let visible_share = smoothstep(
        -LIGHT_DISC_RADIUS,
        LIGHT_DISC_RADIUS,
        cos_light_zenith - cos_horizon,
    );
    if visible_share <= 0.0 {
        return Vec3::ZERO;
    }
    let cos = max(cos_light_zenith, cos_horizon);
    let reach =
        radius_km * radius_km * (cos * cos - 1.0) + ATMOSPHERE_RADIUS_KM * ATMOSPHERE_RADIUS_KM;
    let length_km = -radius_km * cos + max(reach, 0.0).sqrt();
    let mut depth = Vec3::ZERO;
    for step in 0..STEP_COUNT {
        let along_km = (step as f32 + 0.5) / STEP_COUNT as f32 * length_km;
        let radius =
            (radius_km * radius_km + along_km * along_km + 2.0 * radius_km * cos * along_km).sqrt();
        depth += extinction_per_km(max(radius - GROUND_RADIUS_KM, 0.0), haze_scale);
    }
    let depth = depth * (length_km / STEP_COUNT as f32);
    Vec3::new((-depth.x).exp(), (-depth.y).exp(), (-depth.z).exp()) * visible_share
}
