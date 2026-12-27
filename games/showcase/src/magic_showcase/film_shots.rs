//! The level plays as a film. Every `CameraShot` entity drives the camera from its start until a later shot starts;
//! after the last one `FilmLoop` loads the scene again, so that a broken statue stands whole.

use plana_core::angle::Degrees;
use plana_core::asset_path::{ScenePath, UiScreenPath};
use plana_core::math::{Vec3, WorldPosition, mix, rotation_facing};
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::game_state::SceneLoadRequest;
use plana_gameplay::ui::OpenScreenRequest;
use plana_world::components::{Camera, DepthOfField, Projection, Transform};
use plana_world::entity::EntityRef;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::Entities;
use plana_world::world::params::{Res, Sender};
use plana_world::{Component, Reflect};

use super::timed_effects::move_parts;
use super::{smooth_ramp, wobble};

const HANDHELD_HZ: f32 = 0.37;
const SHAKE_HZ: f32 = 7.3;
const AIM_SWAY_PER_METER: f32 = 0.18;

/// Showcase: one film shot, which drives the camera until the next one
#[derive(Clone, Debug, Reflect, Component)]
pub struct CameraShot {
    pub camera: EntityRef,
    pub start_sec: f32,
    #[field(default = 1.0)]
    pub duration_sec: f32,
    pub from_m: Vec3,
    pub to_m: Vec3,
    pub look_from_m: Vec3,
    pub look_to_m: Vec3,
    #[field(default = Degrees(40.0))]
    pub fov_from_deg: Degrees,
    #[field(default = Degrees(40.0))]
    pub fov_to_deg: Degrees,
    #[field(default = 10.0)]
    pub focus_distance_m: f32,
    #[field(default = 8.0)]
    pub aperture_f_stop: f32,
    #[field(default = 0.012)]
    pub handheld_m: f32,
    pub shake_start_sec: f32,
    pub shake_m: f32,
    #[field(default = 0.6)]
    pub shake_fall_sec: f32,
    #[field(default = true)]
    pub eased: bool,
    #[field(transient, read_only)]
    pub age_sec: f32,
}

/// Showcase: opens a screen over the film and plays it again when it ends
#[derive(Clone, Debug, Reflect, Component)]
pub struct FilmLoop {
    pub scene: ScenePath,
    pub screen: UiScreenPath,
    #[field(default = 10.0)]
    pub end_sec: f32,
    #[field(transient, read_only)]
    pub age_sec: f32,
    #[field(transient, read_only)]
    pub opened: bool,
    #[field(transient, read_only)]
    pub ended: bool,
}

impl CameraShot {
    /// How far the shot is between its two ends.
    fn progress(&self) -> f32 {
        let elapsed = ((self.age_sec - self.start_sec) / self.duration_sec).clamp(0.0, 1.0);
        if self.eased {
            smooth_ramp(elapsed)
        } else {
            elapsed
        }
    }

    /// Where the camera stands and the point it looks at.
    fn frame(&self) -> (Vec3, Vec3) {
        let shaken_sec = self.age_sec - self.shake_start_sec;
        let shake_m = if shaken_sec >= 0.0 {
            self.shake_m * (-shaken_sec / self.shake_fall_sec).exp()
        } else {
            0.0
        };
        let sway = wobble(self.age_sec, HANDHELD_HZ) * self.handheld_m;
        let jolt = wobble(self.age_sec, SHAKE_HZ) * shake_m;
        let progress = self.progress();
        let here = mix(self.from_m, self.to_m, progress) + sway * 0.75 + jolt * 0.6;
        let look_at = mix(self.look_from_m, self.look_to_m, progress);
        let aim = look_at + (sway + jolt) * ((look_at - here).length() * AIM_SWAY_PER_METER);
        (here, aim)
    }
}

fn direct_camera(
    entities: &Entities,
    time: Res<FixedTime>,
    mut shots: Query<&mut CameraShot>,
    mut cameras: Query<(
        &mut Transform,
        Option<&mut Projection>,
        Option<&mut DepthOfField>,
        Option<&mut Camera>,
    )>,
) {
    for shot in &mut shots {
        shot.age_sec += time.delta_sec;
    }
    let started = shots.iter().filter(|shot| shot.age_sec >= shot.start_sec);
    let Some(shot) = started.max_by(|a, b| a.start_sec.total_cmp(&b.start_sec)) else {
        return;
    };
    let camera = entities.resolve(&shot.camera);
    let Some((mut place, lens, focus, camera)) = camera.and_then(|camera| cameras.get_mut(camera))
    else {
        return;
    };

    let (here, aim) = shot.frame();
    place.edit(|place| {
        place.position = WorldPosition::default().translated(here);
        place.rotation = rotation_facing(aim - here);
    });
    if let Some(lens) = lens {
        lens.fov_y_deg = mix(shot.fov_from_deg, shot.fov_to_deg, shot.progress());
    }
    if let Some(focus) = focus {
        focus.focus_distance_m = shot.focus_distance_m;
        focus.aperture_f_stop = shot.aperture_f_stop;
    }
    let has_just_started = shot.age_sec - shot.start_sec < time.delta_sec;
    if let Some(camera) = camera
        && has_just_started
    {
        camera.mark_cut();
    }
}

fn loop_film(
    time: Res<FixedTime>,
    mut films: Query<&mut FilmLoop>,
    mut screens: Sender<OpenScreenRequest>,
    mut scenes: Sender<SceneLoadRequest>,
) {
    for film in &mut films {
        if !film.opened {
            film.opened = true;
            screens.send(OpenScreenRequest {
                path: film.screen.clone(),
            });
        }
        film.age_sec += time.delta_sec;
        if !film.ended && film.age_sec >= film.end_sec {
            film.ended = true;
            scenes.send(SceneLoadRequest {
                path: Some(film.scene.clone()),
                ..SceneLoadRequest::default()
            });
        }
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<CameraShot>();
    types.component::<FilmLoop>();
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::PrePhysics, direct_camera)
        .after(move_parts);
    systems.add(SystemStage::Gameplay, loop_film);
}
