//! Where things are drawn in a frame that stands between two ticks.

use crate::components::{
    Camera, ChildOf, GameplayKey, GlobalTransform, GlobalVisibility,
    PreviousGlobalTransformRuntime, Projection,
};
use crate::entity::EntityId;
use crate::query::Query;
use crate::time::FrameTime;
use crate::world::params::Res;
use crate::world::{Entities, MAX_PARENT_DEPTH};
use crate::{Resource, SystemParam};
use plana_core::math::slerp_shortest;

/// The camera that this frame is drawn from.
#[derive(Clone, Debug, Default, Resource)]
#[resource(key = GameplayKey)]
pub struct DrawnCamera {
    pub entity: Option<EntityId>,
    pub pose: GlobalTransform,
    pub projection: Projection,
    /// It moves every frame, so what hangs on it must not wait for the ticks.
    pub ahead_of_ticks: bool,
    pub view_cut_serial: u32,
    pub camera_cut_serial: u32,
    pub blend_from_pose: GlobalTransform,
    pub blend_from_projection: Projection,
    pub blend_elapsed_sec: f64,
    pub blend_duration_sec: f64,
    pub frame: u64,
}

impl DrawnCamera {
    pub fn is_blending(&self) -> bool {
        self.blend_elapsed_sec < self.blend_duration_sec
    }
}

/// What a system needs to show an entity between two ticks, whatever the drawn camera does.
#[derive(SystemParam)]
pub struct TickBlends<'w> {
    time: Res<'w, FrameTime>,
    previous: Query<'w, &'static PreviousGlobalTransformRuntime>,
    cameras: Query<'w, &'static Camera>,
}

impl TickBlends<'_> {
    /// The entity one tick ago; `None` when the frame shows the latest tick itself.
    pub fn tick_before(&self, entity: EntityId) -> Option<&PreviousGlobalTransformRuntime> {
        if !self.time.is_between_ticks() {
            return None;
        }
        self.previous
            .get(entity)
            .filter(|previous| previous.tick == self.time.latest_tick - 1)
    }

    pub fn blend(&self, entity: EntityId, current: &GlobalTransform) -> GlobalTransform {
        let Some(previous) = self.tick_before(entity) else {
            return current.clone();
        };
        let was_cut = self
            .cameras
            .get(entity)
            .is_some_and(|camera| camera.cut_serial != previous.camera_cut_serial);
        if was_cut || previous.teleport_serial != current.teleport_serial {
            return current.clone();
        }
        let alpha = self.time.interpolation_alpha.max(0.0);
        let moved = current.position.offset_from(previous.position);
        GlobalTransform {
            position: previous.position + moved * alpha,
            rotation: slerp_shortest(previous.rotation, current.rotation, alpha as f32),
            scale: previous.scale + (current.scale - previous.scale) * alpha as f32,
            teleport_serial: current.teleport_serial,
        }
    }
}

/// What a system needs to tell where an entity is drawn.
#[derive(SystemParam)]
pub struct DrawPoses<'w> {
    entities: &'w Entities,
    ticks: TickBlends<'w>,
    camera: Option<Res<'w, DrawnCamera>>,
    current: Query<'w, &'static GlobalTransform>,
    visibility: Query<'w, &'static GlobalVisibility>,
    parents: Query<'w, &'static ChildOf>,
}

impl DrawPoses<'_> {
    pub fn tick_before(&self, entity: EntityId) -> Option<&PreviousGlobalTransformRuntime> {
        self.ticks.tick_before(entity)
    }

    pub fn is_shown(&self, entity: EntityId) -> bool {
        self.visibility
            .get(entity)
            .is_none_or(|global| global.visible)
    }

    /// Where a hidden entity waited was never drawn, so it appears at its place without sliding there.
    pub fn has_appeared(&self, entity: EntityId) -> bool {
        self.ticks
            .tick_before(entity)
            .is_some_and(|previous| !previous.shown)
            && self.is_shown(entity)
    }

    pub fn resolve(&self, entity: EntityId, current: &GlobalTransform) -> GlobalTransform {
        self.resolve_at_depth(entity, current, 0)
    }

    fn resolve_at_depth(
        &self,
        entity: EntityId,
        current: &GlobalTransform,
        depth: u32,
    ) -> GlobalTransform {
        let camera = self.camera.as_ref().filter(|camera| camera.ahead_of_ticks);
        if let Some(camera) = camera
            && camera.entity == Some(entity)
        {
            return camera.pose.clone();
        }
        let appeared = self.has_appeared(entity);
        let blended = if appeared {
            current.clone()
        } else {
            self.ticks.blend(entity, current)
        };
        if (camera.is_none() && !appeared) || depth >= MAX_PARENT_DEPTH {
            return blended;
        }
        let parent = self
            .parents
            .get(entity)
            .and_then(|child_of| self.entities.resolve(&child_of.parent))
            .filter(|&parent| parent != entity);
        let Some((parent, parent_tick)) =
            parent.and_then(|parent| Some((parent, self.current.get(parent)?)))
        else {
            return blended;
        };
        let parent_drawn = self.resolve_at_depth(parent, parent_tick, depth + 1);
        let parent_blended = if appeared {
            parent_tick.clone()
        } else {
            self.ticks.blend(parent, parent_tick)
        };
        blended.moved_with_parent(&parent_blended, &parent_drawn)
    }
}

impl GlobalTransform {
    /// Moved along when its parent is drawn at `to` instead of `from`.
    #[must_use]
    pub fn moved_with_parent(self, from: &Self, to: &Self) -> Self {
        if from.position == to.position && from.rotation == to.rotation {
            return self;
        }
        let to_parent = from.rotation.inverse();
        let offset = to_parent * self.position.offset_from(from.position).as_vec3();
        Self {
            position: to.position.translated(to.rotation * offset),
            rotation: (to.rotation * to_parent * self.rotation).normalize(),
            ..self
        }
    }
}
