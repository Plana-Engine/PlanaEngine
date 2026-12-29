//! The 3D View of the toon stage: lights and films the character as chosen.

use plana_anim::components::{AnimationGraphPlayer, Expression, SpringBone};
use plana_anim::runtime::SkinnedMeshRuntime;
use plana_asset::humanoid::BoneId;
use plana_core::angle::{Degrees, Radians};
use plana_core::math::{FloatExt, Quat, Vec3, WorldPosition, rotation_facing, smoothing_blend};
use plana_gameplay::camera_rig::step_camera_rigs;
use plana_gameplay::game::GameSystems;
use plana_world::components::{DirectionalLight, Environment, Exposure, Projection, Transform};
use plana_world::entity::EntityId;
use plana_world::query::{Query, With};
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::Entities;
use plana_world::world::params::Res;

use crate::material_showcase::aged_units_view_model::choose_unit;
use crate::toon_showcase::toon_stage::ToonStage;
use crate::toon_showcase::toon_stage_view_model::{ToonChoice, cast_toon_stage};
use crate::ui_showcase::hero_view_3d::film_hero;

fn light_toon_stage(
    choice: Res<ToonChoice>,
    mut cameras: Query<(&ToonStage, &mut Exposure)>,
    mut suns: Query<(&mut Transform, &mut DirectionalLight, &mut Environment)>,
) {
    let (Some((stage, exposure)), Some((mut place, rays, sky))) =
        (cameras.first_mut(), suns.first_mut())
    else {
        return;
    };
    let Some(light) = stage.lights.get(choice.light as usize) else {
        return;
    };
    let side = Radians::from(light.side + Degrees(choice.light_turn));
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

impl ToonStage {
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

fn film_toon_stage(
    entities: &Entities,
    choice: Res<ToonChoice>,
    time: Res<FixedTime>,
    characters: Query<(EntityId, &SkinnedMeshRuntime), With<Expression>>,
    mut cameras: Query<(&mut ToonStage, &mut Transform, &mut Projection)>,
) {
    let Some((stage, mut place, lens)) = cameras.first_mut() else {
        return;
    };
    let Some(view) = stage.views.get(choice.view as usize).cloned() else {
        return;
    };
    if let Some((character, pose)) = characters.first() {
        stage.measure(entities, character, pose);
    }
    let blend = if stage.placed {
        smoothing_blend(stage.follow_per_sec, time.delta_sec)
    } else {
        1.0
    };
    stage.placed = true;
    stage.eye = stage.eye.lerp(view.eye * stage.view_scale, blend);
    stage.look_at = stage.look_at.lerp(view.look_at * stage.view_scale, blend);
    stage.fov_y = stage.fov_y.lerp(view.fov_y, blend);
    place.edit(|place| {
        place.position = WorldPosition::default().translated(stage.eye);
        place.rotation = rotation_facing(stage.look_at - stage.eye);
    });
    lens.fov_y_deg = stage.fov_y;
}

fn express_toon_stage(
    choice: Res<ToonChoice>,
    time: Res<FixedTime>,
    stages: Query<&ToonStage>,
    mut characters: Query<(
        &mut Expression,
        &mut AnimationGraphPlayer,
        Option<&mut SpringBone>,
    )>,
) {
    let (Some(stage), Some((face, player, springs))) = (stages.first(), characters.first_mut())
    else {
        return;
    };
    let mood = stage.moods.get(choice.mood as usize);
    let pose = stage.poses.get(choice.pose as usize);
    let (Some(mood), Some(pose)) = (mood, pose) else {
        return;
    };
    let blend = smoothing_blend(stage.follow_per_sec, time.delta_sec);
    let follow = |value: &mut f32, goal| *value = (*value).lerp(goal, blend);
    player.custom_state_name = Some(pose.name);
    if let Some(springs) = springs {
        follow(&mut springs.headwind_strength, pose.headwind_strength);
    }
    follow(&mut face.pupil_scale, mood.pupil_scale);
    follow(
        &mut face.eye_catchlight_strength,
        mood.eye_catchlight_strength,
    );
    follow(&mut face.eye_tremble_strength, mood.eye_tremble_strength);
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::Gameplay, light_toon_stage)
        .after(cast_toon_stage)
        .after(film_hero)
        .after(choose_unit);
    systems
        .add(SystemStage::Gameplay, film_toon_stage)
        .after(step_camera_rigs)
        .after(light_toon_stage);
    systems
        .add(SystemStage::Gameplay, express_toon_stage)
        .after(film_toon_stage);
}
