//! The waters of a scene.

use std::sync::Arc;

use plana_asset::sea_shore::SeaShoreMap;
use plana_asset::water_flow::{RiverBanks, WaterFlowMap};
use plana_core::asset_path::{
    MaterialPath, ParticleEffectPath, PrefabPath, SeaShorePath, WaterFlowPath,
};
use plana_core::math::Vec2;
use plana_world::entity::EntityRef;
use plana_world::{Component, Reflect};

use crate::WaterKey;
use crate::sea_waves::{SeaSurface, SeaWaves};

/// Running water baked over a terrain model; place it where the terrain is
#[derive(Clone, Debug, Reflect, Component)]
pub struct River {
    /// Key of the cooked .water.json, such as game://water/stream.water.json
    pub flow: Option<WaterFlowPath>,
}

/// A baked river.
#[derive(Debug)]
pub struct RiverFlow {
    pub map: WaterFlowMap,
    /// None for a map without water.
    pub banks: Option<Arc<RiverBanks>>,
}

/// The loaded flow of a river and what it wets
#[derive(Clone, Debug, Reflect, Component)]
#[component(key = WaterKey, runtime_of = River)]
pub struct RiverRuntime {
    /// None when it could not be read.
    #[field(skip)]
    pub flow: Option<Arc<RiverFlow>>,
}

/// A beach the waves of the sea run up; place it where its terrain is
#[derive(Clone, Debug, Reflect, Component)]
pub struct SeaShore {
    /// Key of the cooked .shore.json, such as game://water/beach.shore.json
    pub shore: Option<SeaShorePath>,
}

/// The loaded beach
#[derive(Clone, Debug, Reflect, Component)]
#[component(key = WaterKey, runtime_of = SeaShore)]
pub struct SeaShoreRuntime {
    /// None when it could not be read.
    #[field(skip)]
    pub map: Option<Arc<SeaShoreMap>>,
}

/// Water that does not run, with its surface at the entity's origin
#[derive(Clone, Debug, Reflect, Component)]
pub struct StillWater {
    /// Half the size of the surface along the entity's X and Z
    #[field(default = Vec2::splat(5.0), at_least = 0.0)]
    pub half_extents_xz_m: Vec2,
    /// From the surface down to the bottom
    #[field(default = 2.0, at_least = 0.0)]
    pub depth_m: f32,
}

/// Open water with wind waves that run along the entity's -Z; its height is the tide
#[derive(Clone, Debug, PartialEq, Reflect, Component)]
pub struct Sea {
    /// Half the size of the surface along the entity's X and Z
    #[field(default = Vec2::splat(2000.0), at_least = 0.0)]
    pub half_extents_xz_m: Vec2,
    /// From the still surface down to the bottom; shallow water makes lower waves
    #[field(default = 20.0, at_least = 0.1)]
    pub depth_m: f32,
    /// Wind that raised the waves: 4 is a light breeze, 8 fresh, 15 near a gale
    #[field(default = 8.5, at_least = 0.5)]
    pub wind_speed_mps: f32,
    /// How far the wind blew over open water; a longer way makes higher and longer waves
    #[field(default = 45_000.0, at_least = 100.0)]
    pub fetch_m: f32,
    /// Cooked material key; its shader reads the waves. Empty: the sea moves things but is not seen
    pub material: Option<MaterialPath>,
}

/// The waves of the sea at this tick
#[derive(Clone, Debug, Reflect, Component)]
#[component(key = WaterKey, runtime_of = Sea)]
pub struct SeaRuntime {
    #[field(skip)]
    pub waves: Option<Arc<SeaWaves>>,
    /// None until the sea has moved once.
    #[field(skip)]
    pub surface: Option<Arc<SeaSurface>>,
    /// The surface one tick earlier; none when time jumped.
    #[field(skip)]
    pub tick_before: Option<Arc<SeaSurface>>,
    /// The first of the scene.
    #[field(skip)]
    pub beach: Option<EntityRef>,
}

/// What appears where a body drops into this water
#[derive(Clone, Debug, Reflect, Component)]
pub struct WaterSplash {
    /// Spawned at the surface; it must remove itself, as a ParticleEffect that plays once does
    pub prefab: Option<PrefabPath>,
    /// A body that falls slower than this makes waves only
    #[field(default = 1.0, at_least = 0.0)]
    pub min_drop_speed_mps: f32,
}

/// What flies up where this water breaks: rapids, waves on a beach
#[derive(Clone, Debug, Reflect, Component)]
pub struct WaterSpray {
    /// Particle effect that plays near the camera while water breaks; its forward is up and downstream
    pub effect: Option<ParticleEffectPath>,
}
