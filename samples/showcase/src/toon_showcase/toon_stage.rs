//! The stage of the toon level: the sun, the sky and the camera follow what is chosen.

use plana_anim::components::Expression;
use plana_anim::runtime::SkinnedMeshRuntime;
use plana_asset::humanoid::BoneId;
use plana_core::angle::{Degrees, Radians};
use plana_core::asset_path::UiScreenPath;
use plana_core::math::{Quat, Vec3, WorldPosition, rotation_facing, smoothing_blend};
use plana_gameplay::camera_rig::step_camera_rigs;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::ui::OpenScreenRequest;
use plana_world::components::{
    Camera, DirectionalLight, Environment, Exposure, Projection, Transform,
};
use plana_world::entity::{EntityId, EntityRef};
use plana_world::query::{Query, With};
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::Entities;
use plana_world::world::params::{Res, Sender};
use plana_world::{Component, Reflect};

use crate::material_showcase::aged_units_stage::aim_at_unit;
use crate::toon_showcase::toon_acting::cast_toon_character;
use crate::toon_showcase::toon_looks::ToonLooks;
use crate::toon_showcase::toon_looks_view_model::ToonChoice;
use crate::ui_showcase::hero_stage::film_hero;

/// Toon showcase: films the character from the chosen view and opens the screen
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Camera, ToonLooks))]
pub struct ToonCamera {
    pub screen: UiScreenPath,
    /// Eye height of the character the views are made for; they scale to a taller or smaller one
    #[field(default = 1.4)]
    pub views_eye_height_m: f32,
    #[field(transient)]
    pub placed: bool,
    #[field(transient)]
    pub filmed: Option<EntityRef>,
    #[field(default = 1.0, transient)]
    pub view_scale: f32,
    #[field(transient)]
    pub eye: Vec3,
    #[field(transient)]
    pub look_at: Vec3,
    #[field(default = Degrees(30.0), transient)]
    pub fov_y: Degrees,
}

fn light_toon_stage(
    choice: Res<ToonChoice>,
    mut cameras: Query<(&ToonLooks, &mut Exposure)>,
    mut suns: Query<(&mut Transform, &mut DirectionalLight, &mut Environment)>,
) {
    let (Some((looks, exposure)), Some((mut place, rays, sky))) =
        (cameras.first_mut(), suns.first_mut())
    else {
        return;
    };
    let Some(light) = looks.lights.get(choice.light as usize) else {
        return;
    };
    let side = Radians::from(light.side + choice.light_turn);
    let turn = Quat::from_axis_angle(Vec3::Y, side.0)
        * Quat::from_axis_angle(Vec3::X, -Radians::from(light.height).0);
    place.edit(|place| place.rotation = turn);
    rays.color = light.color;
    rays.illuminance_lux = light.illuminance_lux;
    sky.sky_texture_path = light.sky_texture_path.clone();
    sky.sky_luminance_nits = light.sky_luminance_nits;
    sky.sky_yaw_deg = light.sky_yaw;
    exposure.ev100 = light.ev100;
}

fn eye_height_m(pose: &SkinnedMeshRuntime) -> Option<f32> {
    const HEAD_JOINT_TO_EYES_M: f32 = 0.06;
    let avatar = pose.avatar.as_ref()?;
    let (joint, offset_m) = match avatar.joint_index(BoneId::LeftEye) {
        Some(eye) => (eye, 0.0),
        None => (avatar.joint_index(BoneId::Head)?, HEAD_JOINT_TO_EYES_M),
    };
    let joint = pose.model_matrices.get(joint as usize)?;
    Some(joint.transform_point3(Vec3::ZERO).y + offset_m)
}

impl ToonCamera {
    /// Measured once per character, so that breathing does not move the camera.
    fn measure(&mut self, entities: &Entities, character: EntityId, pose: &SkinnedMeshRuntime) {
        if entities.resolve(&self.filmed) == Some(character) {
            return;
        }
        let Some(height_m) = eye_height_m(pose) else {
            return;
        };
        self.view_scale = if height_m > 0.0 {
            height_m / self.views_eye_height_m
        } else {
            1.0
        };
        self.filmed = entities.find_ref(character);
    }
}

pub(super) fn film_toon_stage(
    entities: &Entities,
    choice: Res<ToonChoice>,
    time: Res<FixedTime>,
    characters: Query<(EntityId, &SkinnedMeshRuntime), With<Expression>>,
    mut cameras: Query<(&ToonLooks, &mut ToonCamera, &mut Transform, &mut Projection)>,
    mut screens: Sender<OpenScreenRequest>,
) {
    let Some((looks, film, mut place, lens)) = cameras.first_mut() else {
        return;
    };
    let Some(view) = looks.views.get(choice.view as usize).cloned() else {
        return;
    };
    if let Some((character, pose)) = characters.first() {
        film.measure(entities, character, pose);
    }
    let blend = if film.placed {
        smoothing_blend(looks.follow_per_sec, time.delta_sec)
    } else {
        screens.send(OpenScreenRequest {
            path: film.screen.clone(),
        });
        film.placed = true;
        1.0
    };
    film.eye = film.eye.lerp(view.eye * film.view_scale, blend);
    film.look_at = film.look_at.lerp(view.look_at * film.view_scale, blend);
    film.fov_y = film.fov_y.lerp(view.fov_y, blend);
    place.edit(|place| {
        place.position = WorldPosition::default().translated(film.eye);
        place.rotation = rotation_facing(film.look_at - film.eye);
    });
    lens.fov_y_deg = film.fov_y;
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<ToonCamera>();
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::Gameplay, light_toon_stage)
        .after(cast_toon_character)
        .after(film_hero)
        .after(aim_at_unit);
    systems
        .add(SystemStage::Gameplay, film_toon_stage)
        .after(step_camera_rigs)
        .after(light_toon_stage);
}
