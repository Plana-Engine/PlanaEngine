//! Lights and films the character as chosen on the screen, and puts another one in its place.

use plana_anim::components::{AnimationGraphPlayer, Expression, SkinnedMesh, SpringBone};
use plana_anim::runtime::{CharacterModels, SkinnedMeshRuntime};
use plana_asset::humanoid::BoneId;
use plana_core::angle::{Degrees, Radians};
use plana_core::asset_path::{MeshPath, PrefabPath, TexturePath, UiScreenPath};
use plana_core::math::{FloatExt, Quat, Vec3, WorldPosition, rotation_facing, smoothing_blend};
use plana_core::names::file_name;
use plana_core::string_id::StringId;
use plana_core::ui_control::UiRowPlace;
use plana_gameplay::camera_rig::step_camera_rigs;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::ui::{Actions, OpenScreenRequest, UiActions};
use plana_world::components::{
    Camera, DirectionalLight, Environment, Exposure, Mesh, Projection, Transform,
};
use plana_world::entity::{EntityId, EntityRef};
use plana_world::prefab::SpawnOptions;
use plana_world::query::{Query, With};
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::params::{Res, ResMut, Sender};
use plana_world::world::{Commands, Entities};
use plana_world::{Component, Reflect, Resource, ViewModel};

use crate::material_showcase::aged_units::choose_unit;
use crate::ui_showcase::roster_stage::film_hero;

/// Toon showcase: a sun or moon with its sky
#[derive(Clone, Debug, Reflect)]
pub struct ToonLight {
    /// Its text is the key toon_light.<Name>
    pub name: StringId,
    /// Above the horizon
    #[field(default = Degrees(40.0))]
    pub height: Degrees,
    /// 0 lights the character from the front, 90 from the right of the picture, 180 from behind
    #[field(default = Degrees(30.0))]
    pub side: Degrees,
    #[field(default = Vec3::splat(1.0), linear_color)]
    pub color: Vec3,
    #[field(default = 90_000.0)]
    pub illuminance_lux: f32,
    pub sky_texture_path: Option<TexturePath>,
    #[field(default = 10_000.0)]
    pub sky_luminance_nits: f32,
    pub sky_yaw: Degrees,
    #[field(default = 14.0)]
    pub ev100: f32,
}

/// Toon showcase: where the camera stands
#[derive(Clone, Debug, Reflect)]
pub struct ToonView {
    /// Its text is the key toon_view.<Name>
    pub name: StringId,
    pub eye: Vec3,
    pub look_at: Vec3,
    #[field(default = Degrees(30.0))]
    pub fov_y: Degrees,
}

/// Toon showcase: what the eyes of the character tell, as in Expression
#[derive(Clone, Debug, Reflect)]
pub struct ToonMood {
    /// Its text is the key toon_mood.<Name>
    pub name: StringId,
    #[field(default = 1.0)]
    pub pupil_scale: f32,
    #[field(default = 1.0)]
    pub eye_catchlight_strength: f32,
    pub eye_tremble_strength: f32,
}

/// Toon showcase: how the character stands or moves
#[derive(Clone, Debug, Reflect)]
pub struct ToonPose {
    /// The state of the character's animation graph; its text is the key toon_pose.<Name>
    pub name: StringId,
    /// The air the character runs into, as in SpringBone
    pub headwind_strength: f32,
}

/// Toon showcase: films the character and lights it as chosen
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Camera))]
pub struct ToonStage {
    pub screen: UiScreenPath,
    pub lights: Vec<ToonLight>,
    pub views: Vec<ToonView>,
    pub moods: Vec<ToonMood>,
    pub poses: Vec<ToonPose>,
    /// Spawned with the mesh, skeleton and avatar of the chosen model
    pub character: PrefabPath,
    /// Eye height of the character the views are made for; they scale to a taller or smaller one
    #[field(default = 1.4)]
    pub views_eye_height_m: f32,
    #[field(default = 4.0)]
    pub follow_per_sec: f32,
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

/// Toon showcase: the chosen light, view, mood and pose, each by its place in the list
#[derive(Clone, Debug, PartialEq, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
pub struct ToonChoice {
    #[field(transient, read_only)]
    pub light: u32,
    #[field(transient, read_only)]
    pub view: u32,
    #[field(transient, read_only)]
    pub mood: u32,
    #[field(transient, read_only)]
    pub pose: u32,
    /// Degrees the slider adds to the side of the light, -180 to 180
    #[field(transient, read_only)]
    pub light_turn: f32,
}

/// What the player does with the stage.
#[derive(Clone, Debug, UiActions)]
pub enum ToonStageAction {
    ChooseLight(UiRowPlace),
    ChooseView(UiRowPlace),
    ChooseMood(UiRowPlace),
    ChoosePose(UiRowPlace),
    ChooseCharacter(UiRowPlace),
    TurnLight(f32),
}

fn choose_toon_stage(
    actions: Actions<ToonStageAction>,
    stages: Query<&ToonStage>,
    mut choice: ResMut<ToonChoice>,
    mut screens: Sender<OpenScreenRequest>,
) {
    let Some(stage) = stages.first() else {
        return;
    };
    if !stage.placed {
        screens.send(OpenScreenRequest {
            path: stage.screen.clone(),
        });
    }
    let is_in = |row: UiRowPlace, count: usize| (row.item as usize) < count;
    for action in actions.iter() {
        match action {
            ToonStageAction::ChooseLight(row) if is_in(row, stage.lights.len()) => {
                choice.light = row.item;
                choice.light_turn = 0.0;
            }
            ToonStageAction::ChooseView(row) if is_in(row, stage.views.len()) => {
                choice.view = row.item;
            }
            ToonStageAction::ChooseMood(row) if is_in(row, stage.moods.len()) => {
                choice.mood = row.item;
            }
            ToonStageAction::ChoosePose(row) if is_in(row, stage.poses.len()) => {
                choice.pose = row.item;
            }
            ToonStageAction::TurnLight(turn) => choice.light_turn = turn,
            // `cast_toon_stage` puts the character on the stage.
            _ => {}
        }
    }
}

fn cast_toon_stage(
    commands: Commands,
    actions: Actions<ToonStageAction>,
    models: Res<CharacterModels>,
    stages: Query<&ToonStage>,
    characters: Query<(EntityId, &Mesh, &Transform), With<SkinnedMesh>>,
) {
    let (Some(stage), Some((character, mesh, place))) = (stages.first(), characters.first()) else {
        return;
    };
    let on_stage = &mesh.mesh_asset_path;
    let asked = actions.iter().find_map(|action| match action {
        ToonStageAction::ChooseCharacter(row) => {
            let model = models.models.get(row.item as usize)?;
            (Some(&model.mesh) != on_stage.as_ref()).then(|| model.clone())
        }
        _ => None,
    });
    let Some(model) = asked else {
        return;
    };
    commands.despawn(character);
    let options = SpawnOptions::at(place.position)
        .with_rotation(place.rotation)
        .edit_root::<Mesh>(move |mesh| mesh.mesh_asset_path = Some(model.mesh))
        .edit_root::<SkinnedMesh>(move |skin| {
            skin.skeleton_asset_path = Some(model.skeleton);
            skin.avatar_asset_path = Some(model.avatar);
        });
    commands.spawn_prefab(&stage.character, options);
}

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

/// Toon showcase: a light, a view, a mood or a pose to pick
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct ToonChoiceItem {
    pub name_key: String,
    pub current: bool,
}

/// Toon showcase: a character to pick
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct ToonCharacterItem {
    pub name: String,
    pub current: bool,
}

/// Toon showcase: what the player can choose for the stage
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct ToonStageViewModel {
    /// -180 to 180
    pub light_turn: f32,
    pub lights: Vec<ToonChoiceItem>,
    pub views: Vec<ToonChoiceItem>,
    pub moods: Vec<ToonChoiceItem>,
    pub poses: Vec<ToonChoiceItem>,
    pub characters: Vec<ToonCharacterItem>,
}

fn choice_items(
    prefix: &str,
    names: impl Iterator<Item = StringId>,
    current: u32,
) -> Vec<ToonChoiceItem> {
    (0..)
        .zip(names)
        .map(|(index, name)| ToonChoiceItem {
            name_key: format!("{prefix}.{name}"),
            current: index == current,
        })
        .collect()
}

/// "game://models/toon_2a7/toon_2a7.vrm" is shown as "toon_2a7".
fn model_name(mesh: &MeshPath) -> &str {
    let file = file_name(mesh.as_str());
    file.rsplit_once('.').map_or(file, |(name, _)| name)
}

fn view_toon_stage(
    stages: Query<&ToonStage>,
    choice: Res<ToonChoice>,
    models: Res<CharacterModels>,
    characters: Query<&Mesh, With<SkinnedMesh>>,
) -> ToonStageViewModel {
    let Some(stage) = stages.first() else {
        return ToonStageViewModel::default();
    };
    let lights = stage.lights.iter().map(|light| light.name);
    let views = stage.views.iter().map(|view| view.name);
    let moods = stage.moods.iter().map(|mood| mood.name);
    let poses = stage.poses.iter().map(|pose| pose.name);
    let on_stage = characters.first();
    let on_stage = on_stage.and_then(|mesh| mesh.mesh_asset_path.as_ref());
    let characters = models.models.iter().map(|model| ToonCharacterItem {
        name: model_name(&model.mesh).into(),
        current: Some(&model.mesh) == on_stage,
    });
    ToonStageViewModel {
        light_turn: choice.light_turn,
        lights: choice_items("toon_light", lights, choice.light),
        views: choice_items("toon_view", views, choice.view),
        moods: choice_items("toon_mood", moods, choice.mood),
        poses: choice_items("toon_pose", poses, choice.pose),
        characters: characters.collect(),
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<ToonStage>();
    types.resource::<ToonChoice>();
    types.ui_actions::<ToonStageAction>();
    types.view_model(view_toon_stage);
}

pub fn add_systems(systems: &mut GameSystems) {
    systems.add(SystemStage::Gameplay, choose_toon_stage);
    systems
        .add(SystemStage::Gameplay, cast_toon_stage)
        .after(choose_toon_stage);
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
