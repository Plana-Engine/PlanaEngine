//! The Model of the toon stage: the lights, views, moods and poses that a character can be shown in.

use plana_core::angle::Degrees;
use plana_core::asset_path::{PrefabPath, TexturePath, UiScreenPath};
use plana_core::math::Vec3;
use plana_core::string_id::StringId;
use plana_gameplay::game::GameTypes;
use plana_world::components::Camera;
use plana_world::entity::EntityRef;
use plana_world::{Component, Reflect};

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

pub fn register_types(types: &mut GameTypes) {
    types.component::<ToonStage>();
}
