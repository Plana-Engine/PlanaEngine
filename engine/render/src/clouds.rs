//! The clouds of a sky with an atmosphere: a pattern that the wind moves, and the light that reaches it.

use plana_core::math::{Vec2, Vec3};

use crate::gpu_types::{CLOUD_HEIGHT_KM, CLOUD_TOWER_HEIGHT_KM, GROUND_RADIUS_KM, GpuClouds};
use crate::scene::RenderScene;
use crate::settings::CLOUD_TILE_KM;
use crate::sky_atmosphere::light_through_atmosphere;

/// `towers` is the place of their texture in the table.
pub fn clouds_of(scene: &RenderScene, to_sun: Vec3, towers: Option<u32>) -> GpuClouds {
    let environment = &scene.environment;
    let Some(atmosphere) = &environment.sky_atmosphere else {
        return GpuClouds::default();
    };
    if environment.cloud_cover <= 0.0 {
        return GpuClouds::default();
    }
    // The pattern moves with the wind, so the camera moves against it.
    let place_in_pattern = |camera_m: f64, travel_m: f32| {
        let tiles = (camera_m - f64::from(travel_m)) * 0.001 / f64::from(CLOUD_TILE_KM);
        (tiles - tiles.floor()) as f32
    };
    let sun_at = |height_km| {
        let radius_km = GROUND_RADIUS_KM + height_km;
        let light = light_through_atmosphere(atmosphere.haze_scale, radius_km, to_sun.y);
        (atmosphere.colors.sunlight_factor * light).to_array()
    };
    let camera = scene.camera.world_origin;
    let travel = scene.weather.cloud_travel_m;
    GpuClouds {
        sun_on_layer: sun_at(CLOUD_HEIGHT_KM),
        cover: environment.cloud_cover,
        sun_on_tower_feet: sun_at(0.5),
        towers_bindless: towers.unwrap_or(GpuClouds::default().towers_bindless),
        sun_on_tower_tops: sun_at(CLOUD_TOWER_HEIGHT_KM),
        pattern_offset: [
            place_in_pattern(camera.x, travel.x),
            place_in_pattern(camera.z, travel.z),
        ],
        padding0: [0; 1],
        padding1: [0; 2],
    }
}

/// Whether the light of the sky need not be worked out again for the other clouds.
pub fn look_alike(a: &GpuClouds, b: &GpuClouds) -> bool {
    const LARGEST_STEP_KM: f32 = 0.5;
    const LARGEST_COVER_STEP: f32 = 0.005;
    if a.cover <= 0.0 && b.cover <= 0.0 {
        return true;
    }
    let [x, z] = [0, 1].map(|axis| {
        let apart = a.pattern_offset[axis] - b.pattern_offset[axis];
        apart - apart.round()
    });
    (a.cover - b.cover).abs() <= LARGEST_COVER_STEP
        && Vec2::new(x, z).length() * CLOUD_TILE_KM as f32 <= LARGEST_STEP_KM
        && a.towers_bindless == b.towers_bindless
}
