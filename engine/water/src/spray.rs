//! Spray over breaking water near the camera.

use std::f32::consts::TAU;

use plana_core::asset_path::ParticleEffectPath;
use plana_core::math::{Vec3, WorldPosition};
use plana_core::random::RandomStream;
use plana_world::Resource;
use plana_world::components::GlobalTransform;
use plana_world::query::Query;
use plana_world::time::FixedTime;
use plana_world::world::params::{Res, ResMut};
use plana_world::world_systems::ActiveCamera;

use crate::WaterKey;
use crate::components::WaterSpray;
use crate::water_at::Waters;

/// A place where water breaks and throws up spray for a moment. Its effect lets go of it when the moment is over.
#[derive(Clone, Debug, Default)]
pub struct WaterSpraySource {
    pub effect: Option<ParticleEffectPath>,
    pub position: WorldPosition,
    pub direction: Vec3,
    pub left_sec: f32,
    /// Raised at each new place.
    pub jump_serial: u32,
}

#[derive(Clone, Debug, Default, Resource)]
#[resource(key = WaterKey)]
pub struct WaterSpraySources {
    pub sources: [WaterSpraySource; 24],
}

/// Looks at one place near the camera, chosen by chance.
fn find_spray(
    waters: &Waters,
    sprays: &Query<&WaterSpray>,
    viewer: WorldPosition,
    random: &mut RandomStream,
) -> Option<WaterSpraySource> {
    const NEAR_M: f32 = 2.0;
    const REACH_M: f32 = 45.0;
    const UP_MPS: f32 = 1.8;
    let away_m = random.next_f32_in(NEAR_M, REACH_M);
    let angle_rad = random.next_f32_in(0.0, TAU);
    let aside = Vec3::new(away_m * angle_rad.cos(), 0.0, away_m * angle_rad.sin());
    let water = waters.find(viewer.translated(aside))?;
    if water.breaking <= random.next_f32() {
        return None;
    }
    let spray = sprays.get(water.water).filter(|it| it.effect.is_some())?;
    Some(WaterSpraySource {
        effect: spray.effect.clone(),
        position: water.surface,
        direction: (water.velocity_mps + Vec3::Y * UP_MPS).normalize(),
        left_sec: random.next_f32_in(0.12, 0.3),
        jump_serial: 0,
    })
}

pub(crate) fn raise_spray(
    time: Res<FixedTime>,
    camera: Res<ActiveCamera>,
    places: Query<&GlobalTransform>,
    waters: Waters,
    sprays: Query<&WaterSpray>,
    mut spray: ResMut<WaterSpraySources>,
) {
    const LOOKS: usize = 6;
    let viewer = (camera.entity)
        .and_then(|camera| places.get(camera))
        .filter(|_| !sprays.is_empty());
    for (index, source) in spray.sources.iter_mut().enumerate() {
        source.left_sec = (source.left_sec - time.delta_sec).max(0.0);
        let Some(viewer) = viewer.filter(|_| source.left_sec <= 0.0) else {
            continue;
        };
        let mut random = RandomStream::from_keys(&[time.tick, index as u64]);
        let mut looks =
            (0..LOOKS).map(|_| find_spray(&waters, &sprays, viewer.position, &mut random));
        if let Some(found) = looks.find_map(|found| found) {
            *source = WaterSpraySource {
                jump_serial: source.jump_serial.wrapping_add(1),
                ..found
            };
        }
    }
}
