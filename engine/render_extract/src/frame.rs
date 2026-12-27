//! What every part of an extraction uses.

use std::collections::HashSet;
use std::sync::Arc;

use plana_asset::asset_manager::{AssetManager, LoadedAsset};
use plana_asset::lease::Lease;
use plana_core::math::Vec3;
use plana_render::scene::Placement;
use plana_world::SystemParam;
use plana_world::components::{GlobalTransform, GlobalVisibility, Name};
use plana_world::draw_pose::{DrawPoses, DrawnCamera};
use plana_world::entity::EntityId;
use plana_world::query::Query;
use plana_world::time::{FixedTime, FrameTime};
use plana_world::world::Entities;
use plana_world::world::params::Res;

use crate::render_tuning::RenderTuning;

#[derive(SystemParam)]
pub(crate) struct Frame<'w> {
    pub entities: &'w Entities,
    pub time: Res<'w, FrameTime>,
    pub tick: Res<'w, FixedTime>,
    pub camera: Res<'w, DrawnCamera>,
    poses: DrawPoses<'w>,
    names: Query<'w, &'static Name>,
}

impl<'w> Frame<'w> {
    /// Where the entity is drawn: a frame may lie between two ticks.
    pub fn drawn_at(&self, entity: EntityId, now: &GlobalTransform) -> GlobalTransform {
        self.poses.resolve(entity, now)
    }
    /// Its pose is then shown as it is, without a way from the tick before.
    pub fn has_appeared(&self, entity: EntityId) -> bool {
        self.poses.has_appeared(entity)
    }
    pub fn poses(&self) -> &DrawPoses<'w> {
        &self.poses
    }
    pub fn name_of(&self, entity: EntityId) -> &str {
        self.names.get(entity).map_or("", |name| &name.name)
    }
    /// From the tick before, at 0, to the latest one, at 1.
    pub fn alpha(&self) -> f64 {
        self.time.interpolation_alpha.clamp(0.0, 1.0)
    }
    /// In seconds of the game.
    pub fn drawn_time_sec(&self) -> f64 {
        (self.time.latest_tick as f64 - 1.0 + self.alpha()) * self.tick.step_sec
    }
    /// How long before the latest tick.
    pub fn behind_sec(&self) -> f32 {
        ((1.0 - self.alpha()) * self.tick.step_sec) as f32
    }
}

pub(crate) struct AssetAccess {
    pub manager: Arc<AssetManager>,
    /// Else what is not there yet is drawn in a later frame.
    pub wait: bool,
}

impl AssetAccess {
    pub fn load<T: LoadedAsset>(&self, path: &str) -> Lease<T> {
        if self.wait {
            self.manager.load_now(path)
        } else {
            self.manager.load(path)
        }
    }
}

/// How the tuning wants meshes to be drawn.
#[derive(Clone, Copy)]
pub(crate) struct MeshDetail {
    pub lod_distance_scale: f32,
    pub forced_lod: Option<u32>,
}

impl MeshDetail {
    pub fn new(tuning: &RenderTuning) -> Self {
        Self {
            lod_distance_scale: tuning.mesh_lod_distance_scale,
            forced_lod: u32::try_from(tuning.force_mesh_lod).ok(),
        }
    }
}

/// The scene is read every frame, and a problem in it stays: each is logged once.
#[derive(Default)]
pub(crate) struct Problems(HashSet<String>);

impl Problems {
    pub fn report(&mut self, problem: String) {
        if !self.0.contains(&problem) {
            log::error!("{problem}");
            self.0.insert(problem);
        }
    }
}

pub(crate) type Shown<'w, T> = Query<
    'w,
    (
        EntityId,
        &'static GlobalTransform,
        &'static GlobalVisibility,
        &'static T,
    ),
>;

/// Leaves out the hidden ones of a `Shown`.
macro_rules! each_visible {
    ($shown:expr) => {
        $shown
            .iter()
            .filter(|(_, _, visibility, _)| visibility.visible)
            .map(|(entity, place, _, component)| (entity, place, component))
    };
}
pub(crate) use each_visible;

pub(crate) fn placement_of(place: &GlobalTransform) -> Placement {
    Placement {
        position: place.position,
        rotation: place.rotation,
        scale: place.scale,
    }
}

/// Whether a box with these half sizes holds anything.
pub(crate) fn has_volume(half_extents_m: Vec3) -> bool {
    half_extents_m.x > 0.0 && half_extents_m.y > 0.0 && half_extents_m.z > 0.0
}
