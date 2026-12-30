//! The Model of the bench's stage: the camera moves to the selected part, and the light grows with the parts that are built.

use plana_core::angle::Radians;
use plana_core::math::{FloatExt, Quat, Vec3, smoothing_blend};
use plana_gameplay::camera_rig::step_camera_rigs;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_world::components::{Camera, DepthOfField, PointLight, Transform};
use plana_world::entity::EntityId;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::params::Res;
use plana_world::{Component, Reflect};

use super::scan_stage::turn_scan_camera;
use super::ui_pages::UiPages;
use super::workbench::{BenchWork, Workbench};

/// The page whose camera films the bench.
pub(super) const PAGE: &str = "workbench";

/// UI showcase: a light that grows with the parts that are built
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(PointLight))]
pub struct BenchLight {
    /// Without any part
    pub intensity_lm: f32,
    #[field(default = 2.0)]
    pub follow_per_sec: f32,
}

/// UI showcase: a camera that moves to the chosen part
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Camera))]
pub struct BenchCamera {
    /// How far right of the middle the part is, for each meter of distance
    pub side_ratio: f32,
    #[field(default = 3.0)]
    pub follow_per_sec: f32,
    /// The first time it does not travel
    #[field(transient)]
    pub placed: bool,
}

fn light_bench(
    time: Res<FixedTime>,
    benches: Query<&Workbench>,
    mut lights: Query<(&BenchLight, &mut PointLight)>,
) {
    let Some(bench) = benches.first() else {
        return;
    };
    let built = bench.parts.iter().filter(|part| part.built);
    let scale: f32 = built.map(|part| part.light_scale).product();
    for (light, point) in &mut lights {
        let blend = smoothing_blend(light.follow_per_sec, time.delta_sec);
        point.intensity_lm = point.intensity_lm.lerp(light.intensity_lm * scale, blend);
    }
}

/// Looks at the chosen part from its own side, and keeps it off the middle so that the text has room.
pub(super) fn film_bench(
    time: Res<FixedTime>,
    pages: Res<UiPages>,
    work: Res<BenchWork>,
    benches: Query<(EntityId, &Workbench)>,
    mut cameras: Query<(EntityId, &mut BenchCamera, &mut DepthOfField)>,
    mut places: Query<&mut Transform>,
) {
    let Some((bench, workbench)) = benches.first() else {
        return;
    };
    let Some((camera, film, focus)) = cameras.first_mut() else {
        return;
    };
    let Some(part) = workbench.parts.get(work.selected as usize) else {
        return;
    };
    let turn = Quat::from_axis_angle(Vec3::Y, Radians::from(part.yaw).0)
        * Quat::from_axis_angle(Vec3::X, Radians::from(part.pitch).0);
    let from_origin = Vec3::Y * part.height_m
        - turn * Vec3::X * (film.side_ratio * part.distance_m)
        - turn * Vec3::NEG_Z * part.distance_m;
    let Some(goal) = places
        .get(bench)
        .map(|place| place.position.translated(from_origin))
    else {
        return;
    };

    let blend = if film.placed && pages.shows(PAGE) {
        smoothing_blend(film.follow_per_sec, time.delta_sec)
    } else {
        1.0
    };
    if let Some(mut eye) = places.get_mut(camera) {
        eye.edit(|eye| {
            let way = goal.offset_from(eye.position).as_vec3();
            eye.position = eye.position.translated(way * blend);
            eye.rotation = eye.rotation.slerp(turn, blend);
        });
    }
    focus.focus_distance_m = focus.focus_distance_m.lerp(part.distance_m, blend);
    film.placed = true;
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<BenchLight>();
    types.component::<BenchCamera>();
}

pub fn add_systems(systems: &mut GameSystems) {
    systems.add(SystemStage::Gameplay, light_bench);
    systems
        .add(SystemStage::Gameplay, film_bench)
        .after(step_camera_rigs)
        .after(turn_scan_camera);
}
