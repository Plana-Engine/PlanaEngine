//! Lights and films the character as chosen on the screen, and puts another one in its place.

use plana_anim::components::{AnimationGraphPlayer, Expression, SkinnedMesh, SpringBone};
use plana_anim::runtime::{CharacterModels, SkinnedMeshRuntime};
use plana_asset::humanoid::BoneId;
use plana_core::angle::{Degrees, Radians};
use plana_core::asset_path::{MeshPath, PrefabPath, TexturePath, UiScreenPath};
use plana_core::math::{FloatExt, Quat, Vec3, WorldPosition, rotation_facing, smoothing_blend};
use plana_core::string_id::StringId;
use plana_core::ui_control::UiControlValue;
use plana_gameplay::camera_rig::step_camera_rigs;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::ui::{OpenScreenRequest, UiActionMessage};
use plana_world::components::{
    Camera, DirectionalLight, Environment, Exposure, Mesh, Projection, Transform,
};
use plana_world::entity::{EntityId, EntityRef};
use plana_world::prefab::SpawnOptions;
use plana_world::query::{Query, With};
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::params::{Messages, Res, ResMut, Sender};
use plana_world::world::{Commands, Entities};
use plana_world::{Component, Reflect};

use crate::material_showcase::aged_units::choose_unit;
use crate::ui_showcase::roster_stage::film_hero;

const CHOOSE_LIGHT: &str = "toon_showcase.choose_light";
const CHOOSE_VIEW: &str = "toon_showcase.choose_view";
const CHOOSE_MOOD: &str = "toon_showcase.choose_mood";
const CHOOSE_POSE: &str = "toon_showcase.choose_pose";
const CHOOSE_CHARACTER: &str = "toon_showcase.choose_character";
const TURN_LIGHT: &str = "toon_showcase.turn_light";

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

/// What the screens bind.
pub mod shown {
    use plana_world::{Reflect, Resource};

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

    /// Toon showcase: the chosen light, view, mood and pose
    #[derive(Clone, Debug, PartialEq, Reflect, Resource)]
    #[resource(on_scene_load = Reset)]
    pub struct ToonStage {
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
        #[field(transient, read_only)]
        pub lights: Vec<ToonChoiceItem>,
        #[field(transient, read_only)]
        pub views: Vec<ToonChoiceItem>,
        #[field(transient, read_only)]
        pub moods: Vec<ToonChoiceItem>,
        #[field(transient, read_only)]
        pub poses: Vec<ToonChoiceItem>,
        #[field(transient, read_only)]
        pub characters: Vec<ToonCharacterItem>,
    }
}

fn describe_choices(
    prefix: &str,
    names: impl Iterator<Item = StringId>,
    current: u32,
) -> Vec<shown::ToonChoiceItem> {
    (0..)
        .zip(names)
        .map(|(index, name)| shown::ToonChoiceItem {
            name_key: format!("{prefix}.{name}"),
            current: index == current,
        })
        .collect()
}

fn choose_toon_stage(
    actions: Messages<UiActionMessage>,
    stages: Query<&ToonStage>,
    mut shown: ResMut<shown::ToonStage>,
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
    for message in actions.iter() {
        let item = message.row.map(|row| row.item);
        let chosen = |count: usize| item.filter(|&item| (item as usize) < count);
        match message.action.text() {
            CHOOSE_LIGHT => {
                if let Some(light) = chosen(stage.lights.len()) {
                    shown.light = light;
                    shown.light_turn = 0.0;
                }
            }
            CHOOSE_VIEW => shown.view = chosen(stage.views.len()).unwrap_or(shown.view),
            CHOOSE_MOOD => shown.mood = chosen(stage.moods.len()).unwrap_or(shown.mood),
            CHOOSE_POSE => shown.pose = chosen(stage.poses.len()).unwrap_or(shown.pose),
            TURN_LIGHT => {
                if let UiControlValue::Slider(turn) = message.value {
                    shown.light_turn = turn;
                }
            }
            _ => {}
        }
    }
    let shown = &mut *shown;
    let lights = stage.lights.iter().map(|light| light.name);
    shown.lights = describe_choices("toon_light", lights, shown.light);
    let views = stage.views.iter().map(|view| view.name);
    shown.views = describe_choices("toon_view", views, shown.view);
    let moods = stage.moods.iter().map(|mood| mood.name);
    shown.moods = describe_choices("toon_mood", moods, shown.mood);
    let poses = stage.poses.iter().map(|pose| pose.name);
    shown.poses = describe_choices("toon_pose", poses, shown.pose);
}

/// "game://models/toon_2a7/toon_2a7.vrm" is shown as "toon_2a7".
fn model_name(mesh: &MeshPath) -> &str {
    let path = mesh.as_str();
    let file = path.rsplit_once('/').map_or(path, |(_, file)| file);
    file.rsplit_once('.').map_or(file, |(name, _)| name)
}

fn cast_toon_stage(
    commands: Commands,
    actions: Messages<UiActionMessage>,
    models: Res<CharacterModels>,
    stages: Query<&ToonStage>,
    characters: Query<(EntityId, &Mesh, &Transform), With<SkinnedMesh>>,
    mut shown: ResMut<shown::ToonStage>,
) {
    let (Some(stage), Some((character, mesh, place))) = (stages.first(), characters.first()) else {
        return;
    };
    let mut asked = actions
        .iter()
        .filter(|message| message.action.text() == CHOOSE_CHARACTER)
        .filter_map(|message| models.models.get(message.row?.item as usize));
    let mut on_stage = mesh.mesh_asset_path.clone();
    if let Some(model) = asked.find(|model| Some(&model.mesh) != on_stage.as_ref()) {
        on_stage = Some(model.mesh.clone());
        let model = model.clone();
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
    let models = models.models.iter();
    shown.characters = models
        .map(|model| shown::ToonCharacterItem {
            name: model_name(&model.mesh).into(),
            current: Some(&model.mesh) == on_stage.as_ref(),
        })
        .collect();
}

fn light_toon_stage(
    shown: Res<shown::ToonStage>,
    mut cameras: Query<(&ToonStage, &mut Exposure)>,
    mut suns: Query<(&mut Transform, &mut DirectionalLight, &mut Environment)>,
) {
    let (Some((stage, exposure)), Some((mut place, rays, sky))) =
        (cameras.first_mut(), suns.first_mut())
    else {
        return;
    };
    let Some(light) = stage.lights.get(shown.light as usize) else {
        return;
    };
    let side = Radians::from(light.side + Degrees(shown.light_turn));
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
    shown: Res<shown::ToonStage>,
    time: Res<FixedTime>,
    characters: Query<(EntityId, &SkinnedMeshRuntime), With<Expression>>,
    mut cameras: Query<(&mut ToonStage, &mut Transform, &mut Projection)>,
) {
    let Some((stage, mut place, lens)) = cameras.first_mut() else {
        return;
    };
    let Some(view) = stage.views.get(shown.view as usize).cloned() else {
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
    shown: Res<shown::ToonStage>,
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
    let mood = stage.moods.get(shown.mood as usize);
    let pose = stage.poses.get(shown.pose as usize);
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

pub fn register_types(types: &mut GameTypes) {
    types.component::<ToonStage>();
    types.resource::<shown::ToonStage>();
    for action in [
        CHOOSE_LIGHT,
        CHOOSE_VIEW,
        CHOOSE_MOOD,
        CHOOSE_POSE,
        CHOOSE_CHARACTER,
        TURN_LIGHT,
    ] {
        types.ui_action(action);
    }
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
