//! What stands around a prefab or a particle effect that is open by itself: floor, light and camera.

use plana_core::angle::{Degrees, Radians};
use plana_core::asset_path::{ParticleEffectPath, PrefabPath};
use plana_core::math::{DVec3, Quat, Vec3, WorldPosition};
use plana_particles::effect::Render;
use plana_particles::{Effect, Emitter};
use plana_world::components::{
    Camera, DirectionalLight, Environment, ParticleEffect, ParticlePlayback, Projection,
};
use plana_world::prefab::SpawnOptions;
use plana_world::query::Query;
use plana_world::world::World;
use plana_world::world::commands::{Anything, Commands};

use crate::entity_bounds::{Bounds, frame_bounds};

const LEAST_FLOOR_SIZE_M: f64 = 20.0;
const FLOOR_SIZE_PER_RADIUS: f64 = 16.0;
const LEAST_FAR_PLANE_M: f64 = 500.0;
const FAR_PLANE_PER_RADIUS: f64 = 40.0;
const PREFAB_VIEW_FROM: DVec3 = DVec3::new(0.55, 0.45, -1.0);
const PARTICLES_VIEW_FROM: DVec3 = DVec3::new(0.0, 0.2, 1.0);
const CAMERA_FOV_Y: Degrees = Degrees(30.0);
const SUN_YAW: Degrees = Degrees(140.7);
const SUN_PITCH: Degrees = Degrees(-44.6);

fn stage_prefab(name: &str) -> PrefabPath {
    PrefabPath::from_text(format!("engine://editor/prefabs/{name}.prefab.json"))
}
fn turn(axis: Vec3, angle: Degrees) -> Quat {
    Quat::from_axis_angle(axis, Radians::from(angle).0)
}

fn spawn_camera(commands: &Commands<'_, Anything>, prefab: &str, subject: &Bounds, from: DVec3) {
    let view = frame_bounds(subject, from, CAMERA_FOV_Y);
    let far_plane_m = (subject.radius_m() * FAR_PLANE_PER_RADIUS).max(LEAST_FAR_PLANE_M) as f32;
    let options = SpawnOptions::at(view.position)
        .with_rotation(view.rotation)
        .with_name("PreviewCamera")
        .edit_root::<Camera>(|camera| camera.order = i32::MAX)
        .edit_root::<Projection>(move |projection| {
            projection.fov_y_deg = CAMERA_FOV_Y;
            projection.far_plane_m = far_plane_m;
        });
    commands.spawn_prefab(&stage_prefab(prefab), options);
}

/// Around a prefab that fills this box. One that brings a light of its own gets no other.
pub fn spawn_prefab_stage(world: &mut World, subject: &Bounds) {
    let brings_light =
        !world.query::<&DirectionalLight>().is_empty() || !world.query::<&Environment>().is_empty();
    let commands = world.commands();
    if !brings_light {
        let sun = SpawnOptions::default()
            .with_rotation(turn(Vec3::Y, SUN_YAW) * turn(Vec3::X, SUN_PITCH))
            .with_name("PreviewSunAndSky");
        commands.spawn_prefab(&stage_prefab("prefab_thumbnail/sun_and_sky"), sun);
    }

    let floor_size_m = (subject.radius_m() * FLOOR_SIZE_PER_RADIUS).max(LEAST_FLOOR_SIZE_M) as f32;
    let center = subject.center();
    let floor = SpawnOptions::at(WorldPosition::new(center.x, subject.min.y, center.z))
        .with_scale(Vec3::new(floor_size_m, 1.0, floor_size_m));
    commands.spawn_prefab(&stage_prefab("preview_stage/floor"), floor);

    let camera = "prefab_thumbnail/thumbnail_camera";
    spawn_camera(&commands, camera, subject, PREFAB_VIEW_FROM);
    world.apply_commands();
    world.sync_transforms();
}

/// Where an emitter's middling particles go, thrown along the axis and all around the rim of its cone. What is thrown
/// up is followed until it is back on the floor; what falls or flies to all sides hangs above it.
fn emitter_path(emitter: &Emitter) -> Bounds {
    const RIM_DIRECTIONS: u32 = 8;
    const PATH_STEPS: u32 = 32;
    let middle = |least: f32, most: f32| f32::midpoint(least, most);
    let lifetime_sec = middle(emitter.lifetime.sec.min, emitter.lifetime.sec.max);
    let cone = &emitter.cone_velocity;
    let speed_mps = middle(cone.speed_mps.min, cone.speed_mps.max);
    let scales = emitter
        .size_over_life
        .scale
        .keys
        .iter()
        .map(|key| key.value);
    let largest_scale = scales.reduce(f32::max).map_or(1.0, |scale| scale.max(0.0));
    let half_size_m = middle(emitter.size.m.min, emitter.size.m.max) * largest_scale * 0.5;
    let stands_m = match &emitter.render {
        Render::Sprite(sprite) => sprite
            .standing
            .as_ref()
            .map(|standing| standing.height_ratio),
        _ => None,
    };
    let stands_m = stands_m.unwrap_or(0.0) * 2.0 * half_size_m;
    let margin_m = half_size_m
        + emitter
            .spawn_sphere
            .radius_m
            .max(emitter.spawn_ring.radius_m);
    let below = Vec3::splat(margin_m);
    let above = Vec3::new(margin_m, margin_m.max(stands_m), margin_m);

    let is_thrown_up = speed_mps > 0.0 && cone.half_angle_deg.0 <= 90.0;
    let (rim_sin, rim_cos) = Radians::from(cone.half_angle_deg).0.sin_cos();
    let step_sec = lifetime_sec / PATH_STEPS as f32;
    let around_rim = (0..RIM_DIRECTIONS).map(|direction| {
        let around = std::f32::consts::TAU * direction as f32 / RIM_DIRECTIONS as f32;
        Vec3::new(rim_sin * around.cos(), rim_cos, rim_sin * around.sin())
    });

    let mut bounds = Bounds::default();
    for direction in around_rim.chain([Vec3::Y]) {
        let mut velocity = direction * speed_mps;
        let mut position = Vec3::ZERO;
        for _ in 0..=PATH_STEPS {
            if is_thrown_up && position.y < 0.0 {
                break;
            }
            bounds = bounds.joined_with(Bounds {
                min: (position - below).as_dvec3(),
                max: (position + above).as_dvec3(),
            });
            velocity += emitter.acceleration.mps2 * step_sec;
            velocity *= (-emitter.drag.per_sec * step_sec).exp();
            position += velocity * step_sec;
        }
    }
    bounds
}

/// An effect that ends is played again and again.
fn playback_of(effect: &Effect) -> ParticlePlayback {
    let goes_on =
        |emitter: &Emitter| emitter.spawn.spawns_over_time() && emitter.spawn.duration_sec <= 0.0;
    if effect.emitters.iter().any(goes_on) {
        ParticlePlayback::Continuous
    } else {
        ParticlePlayback::Repeat
    }
}

/// Plays the effect toward up, by night when it gives light.
pub fn spawn_particle_stage(world: &mut World, effect: &Effect) {
    let paths = effect.emitters.iter().map(emitter_path);
    let mut subject = paths.reduce(Bounds::joined_with).unwrap_or_default();
    // An effect that mostly falls hangs above the floor; any other one starts on it.
    let height_m = if -subject.min.y > subject.max.y {
        -subject.min.y
    } else {
        0.0
    };
    subject.min.y = (subject.min.y + height_m).max(0.0);
    subject.max.y += height_m;

    let time = if effect.gives_light() { "night" } else { "day" };
    let commands = world.commands();
    let stage = stage_prefab(&format!("particle_preview/{time}_stage"));
    commands.spawn_prefab(&stage, SpawnOptions::default());
    let camera = format!("particle_preview/{time}_camera");
    spawn_camera(&commands, &camera, &subject, PARTICLES_VIEW_FROM);

    let shown = ParticleEffect {
        effect_path: Some(ParticleEffectPath::from_text(&effect.path)),
        playback: playback_of(effect),
    };
    let playing = SpawnOptions::at(WorldPosition::new(0.0, height_m, 0.0))
        .with_rotation(turn(Vec3::X, Degrees(90.0)))
        .with_root(shown);
    commands.spawn_prefab(&stage_prefab("particle_preview/effect"), playing);
    world.apply_commands();
    world.sync_transforms();
}

/// After an edit that may have made the effect one that ends, or one that goes on.
pub fn update_particle_stage(world: &mut World, effect: &Effect) {
    let playback = playback_of(effect);
    for shown in &mut world.split::<Query<&mut ParticleEffect>>() {
        let shows_it = shown.effect_path.as_deref() == Some(&effect.path);
        if shows_it && shown.playback != playback {
            shown.playback = playback;
        }
    }
}
