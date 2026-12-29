//! Keeps where everything stood when a tick began, so that frames can be drawn between two ticks.

use plana_anim::runtime::SkinnedMeshRuntime;
use plana_world::changes::SeenChanges;
use plana_world::components::{
    Camera, GlobalTransform, GlobalVisibility, PreviousGlobalTransformRuntime, RUNTIME_WRITE,
    RuntimeKey,
};
use plana_world::entity::EntityId;
use plana_world::query::Query;
use plana_world::scheduler::Scheduler;
use plana_world::system::{SystemStage, WhilePaused};
use plana_world::world::params::SrvMut;
use plana_world::world::{Service, World};

type Places = (
    &'static GlobalTransform,
    Option<&'static GlobalVisibility>,
    Option<&'static Camera>,
    Option<&'static SkinnedMeshRuntime>,
);

/// What the last tick start has recorded already.
#[derive(Default)]
pub(crate) struct RecordedPlaces(SeenChanges);
impl Service for RecordedPlaces {
    const SERVICE_NAME: &'static str = "RecordedPlaces";
    type Key = RuntimeKey;
    fn after_restore(&mut self) {
        *self = Self::default();
    }
}

pub(crate) fn record_tick_start_places(
    places: Query<Places>,
    mut records: Query<(EntityId, &mut PreviousGlobalTransformRuntime)>,
    mut recorded: SrvMut<RecordedPlaces>,
) {
    for block in recorded.0.take_changed(&[&places]) {
        for (entity, previous) in records.iter_mut_in(block) {
            let Some((current, visibility, camera, shown)) = places.get(entity) else {
                continue;
            };
            *previous = PreviousGlobalTransformRuntime {
                position: current.position,
                rotation: current.rotation,
                scale: current.scale,
                teleport_serial: current.teleport_serial,
                camera_cut_serial: camera.map_or(0, |camera| camera.cut_serial),
                is_recorded: true,
                shown: visibility.is_none_or(|global| global.visible),
                skinning_matrices: shown
                    .filter(|shown| !shown.shows_leader_pose)
                    .map(|shown| shown.skinning_matrices.clone())
                    .unwrap_or_default(),
            };
        }
    }
}

pub(crate) fn add_interpolation(world: &mut World, systems: &mut Scheduler) {
    world.set_service(RecordedPlaces::default());
    systems
        .add_with(&RUNTIME_WRITE, SystemStage::Input, record_tick_start_places)
        .after(plana_water::move_seas)
        .in_pause(WhilePaused::RunsInAnyPause);
}
