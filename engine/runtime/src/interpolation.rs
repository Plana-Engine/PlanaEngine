//! Keeps where everything stood when a tick began, so that frames can be drawn between two ticks.

use plana_anim::runtime::SkinnedMeshRuntime;
use plana_world::components::{
    Camera, GlobalTransform, GlobalVisibility, PreviousGlobalTransformRuntime, RUNTIME_WRITE,
};
use plana_world::query::Query;
use plana_world::scheduler::Scheduler;
use plana_world::system::{SystemStage, WhilePaused};
use plana_world::time::FixedTime;
use plana_world::world::params::Res;

type RecordedPlaces<'w> = Query<
    'w,
    (
        &'static mut PreviousGlobalTransformRuntime,
        &'static GlobalTransform,
        Option<&'static GlobalVisibility>,
        Option<&'static Camera>,
        Option<&'static SkinnedMeshRuntime>,
    ),
>;

pub(crate) fn record_tick_start_places(time: Res<FixedTime>, mut places: RecordedPlaces) {
    for (previous, current, visibility, camera, shown) in &mut places {
        previous.position = current.position;
        previous.rotation = current.rotation;
        previous.scale = current.scale;
        previous.teleport_serial = current.teleport_serial;
        previous.camera_cut_serial = camera.map_or(0, |camera| camera.cut_serial);
        previous.tick = time.tick;
        previous.shown = visibility.is_none_or(|global| global.visible);
        previous.skinning_matrices = shown
            .filter(|shown| !shown.shows_leader_pose)
            .map(|shown| shown.skinning_matrices.clone())
            .unwrap_or_default();
    }
}

pub fn add_interpolation_systems(systems: &mut Scheduler) {
    systems
        .add_with(&RUNTIME_WRITE, SystemStage::Input, record_tick_start_places)
        .after(plana_water::move_seas)
        .in_pause(WhilePaused::RunsInAnyPause);
}
