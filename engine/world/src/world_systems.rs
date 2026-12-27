//! The systems of the world module: transforms and the active camera.

use crate::components::{Camera, Name, Transform};
use crate::entity::EntityId;
use crate::query::Query;
use crate::resource;
use crate::scheduler::Scheduler;
use crate::system::{SystemStage, WhilePaused};
use crate::world::params::ResMut;
use crate::world::transform_sync::{sync_animated_transforms, sync_transforms};
use crate::world::{Entities, WORLD_WRITE, World, WorldKey};
use log::warn;

#[derive(Clone, Copy, Debug, Default)]
pub struct ActiveCamera {
    pub entity: Option<EntityId>,
}
resource!(ActiveCamera, "ActiveCamera", key = WorldKey);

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
    choose_camera(world.entities(), &world.query())
}

fn choose_camera(entities: &Entities, cameras: &Cameras) -> ActiveCameraChoice {
    let mut choice = ActiveCameraChoice::default();
    let mut best_order = 0;
    for (entity, _, camera, _) in cameras.iter().filter(|(_, _, camera, _)| camera.is_active) {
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
    let choice = choose_camera(entities, cameras);
    if choice.ambiguous && choice.entity != previous {
        let name = choice
            .entity
            .and_then(|entity| cameras.get(entity)?.3)
            .map_or("<unnamed>", |name| &name.name);
        warn!(
            "Several active cameras share the highest Order; using '{name}' (the lowest uuid). Give the others \
             IsActive false or a lower Order"
        );
    }
    choice.entity
}

impl World {
    pub fn update_active_camera(&mut self) -> Option<EntityId> {
        let previous = self
            .resource::<ActiveCamera>()
            .and_then(|active| active.entity);
        let entity = pick_active_camera(self.entities(), &self.query(), previous);
        self.set_resource(ActiveCamera { entity });
        entity
    }
}

fn select_active_camera(entities: &Entities, cameras: Cameras, mut active: ResMut<ActiveCamera>) {
    active.entity = pick_active_camera(entities, &cameras, active.entity);
}

pub fn add_world_systems(systems: &mut Scheduler) {
    for (name, stage) in [
        ("world.sync_tick_start_transforms", SystemStage::Input),
        ("world.sync_transforms", SystemStage::Physics),
        ("world.sync_camera_transforms", SystemStage::Gameplay),
    ] {
        systems
            .add_with(&WORLD_WRITE, stage, sync_transforms)
            .named(name)
            .in_pause(WhilePaused::RunsInAnyPause);
    }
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
    systems.add_with(&WORLD_WRITE, SystemStage::FrameUpdate, select_active_camera);
}
