//! The systems of the world module: transforms and the active camera.

use crate::components::{Camera, Name, Transform};
use crate::entity::EntityId;
use crate::resource;
use crate::scheduler::Scheduler;
use crate::system::{System, SystemStage, WhilePaused};
use crate::view::{Comp, each};
use crate::world::params::ResMut;
use crate::world::transform_sync::{TransformAccess, sync_animated_transforms, sync_transforms};
use crate::world::{Entities, WORLD_WRITE, World, WorldKey};
use log::warn;
use plana_core::error::Result;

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

pub fn choose_active_camera(
    entities: &Entities,
    transforms: Comp<Transform>,
    cameras: Comp<Camera>,
) -> ActiveCameraChoice {
    let mut choice = ActiveCameraChoice::default();
    let mut best_order = 0;
    each((transforms, cameras), |entity, (_, camera)| {
        if !camera.is_active {
            return;
        }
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
                choice = ActiveCameraChoice { entity: Some(entity), ambiguous: false };
                best_order = camera.order;
            }
        }
    });
    choice
}

fn pick_active_camera(
    entities: &Entities,
    transforms: Comp<Transform>,
    cameras: Comp<Camera>,
    names: Comp<Name>,
    previous: Option<EntityId>,
) -> Option<EntityId> {
    let choice = choose_active_camera(entities, transforms, cameras);
    if choice.ambiguous && choice.entity != previous {
        let name = choice.entity.and_then(|entity| names.get(entity)).map_or("<unnamed>", |name| &name.name);
        warn!(
            "Several active cameras share the highest Order; using '{name}' (the lowest uuid). Give the others \
             IsActive false or a lower Order"
        );
    }
    choice.entity
}

impl World {
    pub fn update_active_camera(&mut self) -> Option<EntityId> {
        let previous = self.resource::<ActiveCamera>().and_then(|active| active.entity);
        let entity = pick_active_camera(self.entities(), self.comp(), self.comp(), self.comp(), previous);
        self.set_resource(ActiveCamera { entity });
        entity
    }
}

fn select_active_camera(
    entities: &Entities,
    transforms: Comp<Transform>,
    cameras: Comp<Camera>,
    names: Comp<Name>,
    mut active: ResMut<ActiveCamera>,
) {
    active.entity = pick_active_camera(entities, transforms, cameras, names, active.entity);
}

pub fn add_world_systems(scheduler: &mut Scheduler) -> Result<()> {
    let sync =
        |name, stage| System::with_key(name, stage, &WORLD_WRITE, |access: TransformAccess| sync_transforms(access));
    let sync_in_pause = |name, stage| sync(name, stage).in_pause(WhilePaused::RunsInAnyPause);
    scheduler.add_all([
        sync_in_pause("world.sync_tick_start_transforms", SystemStage::Input),
        sync_in_pause("world.sync_transforms", SystemStage::Physics),
        sync_in_pause("world.sync_camera_transforms", SystemStage::Gameplay),
        sync("world.sync_frame_transforms", SystemStage::FrameUpdate),
        System::with_key("world.select_active_camera", SystemStage::FrameUpdate, &WORLD_WRITE, select_active_camera),
        System::with_key(
            "world.sync_animated_transforms",
            SystemStage::Animation,
            &WORLD_WRITE,
            sync_animated_transforms,
        )
        .in_pause(WhilePaused::RunsInAnyPause),
    ])
}
