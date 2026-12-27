use std::f64::consts::{GOLDEN_RATIO, TAU};

use plana_core::angle::{Degrees, Radians};
use plana_core::math::{Quat, Vec3};
use plana_world::components::{Camera, GAMEPLAY_WRITE, GameplayKey};
use plana_world::query::Query;
use plana_world::scheduler::Scheduler;
use plana_world::system::{SystemStage, WhilePaused};
use plana_world::time::FixedTime;
use plana_world::world::params::{Res, Taker};
use plana_world::world::{Request, World};
use plana_world::{Component, Reflect};

/// Lets the camera shake when the game sends a CameraShakeRequest (hits, explosions, footsteps of something big). Only
/// the drawn view moves: the camera's Transform and what the game reads from it stay still
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Camera))]
pub struct CameraShake {
    /// How far a full shake moves the view sideways and up
    #[field(default = 0.08, at_least = 0.0)]
    pub max_offset_m: f32,
    /// How far a full shake turns the view; 0 for a flat 2D view
    #[field(default = Degrees(1.5), range(0.0, 45.0))]
    pub max_angle_deg: Degrees,
    /// How fast the view swings back and forth
    #[field(default = 9.0, at_least = 0.0)]
    pub frequency_hz: f32,
    /// Seconds a full shake takes to end; a weaker one ends sooner
    #[field(default = 0.6, at_least = 0.0)]
    pub fade_out_sec: f32,
}

/// The shake a camera is in, now and one tick ago (runtime only)
#[derive(Clone, Debug, Reflect, Component)]
#[component(key = GameplayKey, runtime_of = CameraShake)]
pub struct CameraShakeRuntime {
    pub strength_fraction: f32,
    pub elapsed_sec: f64,
    pub previous_strength_fraction: f32,
    pub previous_elapsed_sec: f64,
}

/// Shakes every camera that has a CameraShake
#[derive(Clone, Debug, Reflect)]
pub struct CameraShakeRequest {
    /// 1 is a full shake; it adds to a shake still going on, up to a full one
    #[field(default = 1.0, range(0.0, 1.0))]
    pub strength_fraction: f32,
}
impl Request for CameraShakeRequest {}

pub fn register_camera_shake_types(world: &mut World) {
    world.register::<CameraShake>();
    world.register::<CameraShakeRuntime>();
    world.register_request::<CameraShakeRequest>();
}

/// What a shake adds to the drawn camera, in the camera's own axes.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
#[expect(
    dead_code,
    reason = "the camera rig, which is not ported yet, draws with it"
)]
pub(crate) struct ShakePose {
    pub offset_m: Vec3,
    pub turn: Quat,
}

/// `alpha` goes from the previous tick (0) to the current one (1).
#[expect(
    dead_code,
    reason = "the camera rig, which is not ported yet, draws with it"
)]
pub(crate) fn resolve_camera_shake(
    shake: &CameraShake,
    run: &CameraShakeRuntime,
    alpha: f64,
) -> ShakePose {
    let alpha = alpha.clamp(0.0, 1.0);
    let strength = run.previous_strength_fraction
        + (run.strength_fraction - run.previous_strength_fraction) * alpha as f32;
    if !(strength > 0.0) {
        return ShakePose::default();
    }
    let elapsed_sec =
        run.previous_elapsed_sec + (run.elapsed_sec - run.previous_elapsed_sec) * alpha;
    let cycles = elapsed_sec * f64::from(shake.frequency_hz);
    // Two waves whose speeds share no period, so the swing never visibly repeats; each axis has its own.
    let swing = |axis: f64| {
        let radians = (cycles * (1.0 + 0.17 * axis) + 0.37 * axis) * TAU;
        (0.65 * radians.cos() + 0.35 * (radians * GOLDEN_RATIO).sin()) as f32
    };
    // Squared, so the end of a shake is felt as fading rather than as stopping.
    let amount = strength * strength;
    let angle = Radians::from(shake.max_angle_deg).0 * amount;
    let turn = |axis: f64, around: Vec3| Quat::from_axis_angle(around, swing(axis) * angle);
    ShakePose {
        offset_m: Vec3::new(swing(0.0), swing(1.0), 0.0) * (shake.max_offset_m * amount),
        turn: turn(4.0, -Vec3::FORWARD) * turn(3.0, Vec3::UP) * turn(2.0, Vec3::RIGHT),
    }
}

fn step_camera_shakes(
    time: Res<FixedTime>,
    mut requests: Taker<CameraShakeRequest>,
    mut cameras: Query<(&CameraShake, &mut CameraShakeRuntime)>,
) {
    let added: f32 = requests
        .take()
        .iter()
        .map(|request| request.strength_fraction)
        .sum();
    for (shake, run) in &mut cameras {
        run.previous_strength_fraction = run.strength_fraction;
        run.previous_elapsed_sec = run.elapsed_sec;
        let faded = if shake.fade_out_sec > 0.0 {
            time.delta_sec / shake.fade_out_sec
        } else {
            1.0
        };
        let left = (run.strength_fraction - faded).clamp(0.0, 1.0);
        run.strength_fraction = (left + added).min(1.0);
        run.elapsed_sec = if run.strength_fraction > 0.0 {
            run.elapsed_sec + f64::from(time.delta_sec)
        } else {
            0.0
        };
    }
}

pub fn add_camera_shake_systems(systems: &mut Scheduler) {
    // In a pause too: a paused tick makes the previous state equal the current one, which holds the drawn view.
    systems
        .add_with(&GAMEPLAY_WRITE, SystemStage::Gameplay, step_camera_shakes)
        .in_pause(WhilePaused::RunsInAnyPause);
}
