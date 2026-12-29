//! The systems of the world module: transforms and the active camera.

use crate::Resource;
use crate::components::{
    Camera, DirectionalLight, GlobalTransform, GlobalVisibility, Name, Transform,
};
use crate::entity::EntityId;
use crate::query::{Query, With};
use crate::scheduler::Scheduler;
use crate::system::{SystemStage, WhilePaused};
use crate::world::params::ResMut;
use crate::world::{Entities, WORLD_WRITE, World, WorldKey};
use log::warn;

pub use crate::world::transform_sync::{
    sync_animated_transforms, sync_camera_transforms, sync_transforms,
};

#[derive(Clone, Copy, Debug, Default, Resource)]
#[resource(key = WorldKey)]
pub struct ActiveCamera {
    pub entity: Option<EntityId>,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct ActiveCameraChoice {
    pub entity: Option<EntityId>,
    /// Another camera has the same order.
    pub ambiguous: bool,
}

type Cameras<'w> = Query<
    'w,
    (
        EntityId,
        &'static Transform,
        &'static Camera,
        Option<&'static Name>,
    ),
>;

pub fn choose_active_camera(world: &World) -> ActiveCameraChoice {
    choose_active_camera_of(world, |_| true)
}

pub fn choose_active_camera_of(
    world: &World,
    counts: impl Fn(EntityId) -> bool,
) -> ActiveCameraChoice {
    choose_camera(world.entities(), &world.query(), counts)
}

fn choose_camera(
    entities: &Entities,
    cameras: &Cameras,
    counts: impl Fn(EntityId) -> bool,
) -> ActiveCameraChoice {
    let mut choice = ActiveCameraChoice::default();
    let mut best_order = 0;
    let cameras =
        (cameras.iter()).filter(|(entity, _, camera, _)| camera.is_active && counts(*entity));
    for (entity, _, camera, _) in cameras {
        match choice.entity {
            Some(best) if camera.order == best_order => {
                choice.ambiguous = true;
                // Entity ids change when a scene is loaded again; UUIDs do not.
                if entities.uuid(entity) < entities.uuid(best) {
                    choice.entity = Some(entity);
                }
            }
            Some(_) if camera.order < best_order => {}
            _ => {
                choice = ActiveCameraChoice {
                    entity: Some(entity),
                    ambiguous: false,
                };
                best_order = camera.order;
            }
        }
    }
    choice
}

fn pick_active_camera(
    entities: &Entities,
    cameras: &Cameras,
    previous: Option<EntityId>,
) -> Option<EntityId> {
    let choice = choose_camera(entities, cameras, |_| true);
    if choice.ambiguous && choice.entity != previous {
        let name = choice
            .entity
            .and_then(|entity| cameras.get(entity)?.3)
            .map_or("<unnamed>", |name| &name.name);
        warn!(
            "Several active cameras share the highest Order; using '{name}' (the lowest uuid). Give the others \
             is_active false or a lower Order"
        );
    }
    choice.entity
}

impl World {
    /// The one `DirectionalLight` that is drawn: of the shown ones, the one with the lowest UUID.
    pub fn find_drawn_sun(&self) -> Option<EntityId> {
        find_drawn_sun(self.entities(), &self.query_filtered())
    }

    pub fn update_active_camera(&mut self) -> Option<EntityId> {
        let previous = self
            .resource::<ActiveCamera>()
            .and_then(|active| active.entity);
        let entity = pick_active_camera(self.entities(), &self.query(), previous);
        self.set_resource(ActiveCamera { entity });
        entity
    }
}

pub type Suns<'w> = Query<
    'w,
    (EntityId, &'static GlobalVisibility),
    (With<DirectionalLight>, With<GlobalTransform>),
>;

/// `World::find_drawn_sun` for a system.
pub fn find_drawn_sun(entities: &Entities, suns: &Suns) -> Option<EntityId> {
    // Entity ids change when a scene is loaded again; UUIDs do not.
    suns.iter()
        .filter(|(_, visibility)| visibility.visible)
        .map(|(entity, _)| entity)
        .min_by_key(|&entity| entities.uuid(entity))
}

fn update_active_camera(entities: &Entities, cameras: Cameras, mut active: ResMut<ActiveCamera>) {
    active.entity = pick_active_camera(entities, &cameras, active.entity);
}

pub fn add_world_systems(systems: &mut Scheduler) {
    systems
        .add_with(&WORLD_WRITE, SystemStage::Input, sync_transforms)
        .named("world.sync_tick_start_transforms")
        .in_pause(WhilePaused::RunsInAnyPause);
    systems
        .add_with(&WORLD_WRITE, SystemStage::Physics, sync_transforms)
        .in_pause(WhilePaused::RunsInAnyPause);
    systems
        .add_with(&WORLD_WRITE, SystemStage::Gameplay, sync_camera_transforms)
        .in_pause(WhilePaused::RunsInAnyPause);
    systems
        .add_with(
            &WORLD_WRITE,
            SystemStage::Animation,
            sync_animated_transforms,
        )
        .in_pause(WhilePaused::RunsInAnyPause);
    systems
        .add_with(&WORLD_WRITE, SystemStage::FrameUpdate, sync_transforms)
        .named("world.sync_frame_transforms");
    systems.add_with(&WORLD_WRITE, SystemStage::FrameUpdate, update_active_camera);
}
