//! The Model of the toon level: the lights, views, moods and poses that a character can be shown in, and those it is
//! shown in now.

use plana_core::angle::Degrees;
use plana_core::asset_path::{MeshPath, PrefabPath, TexturePath};
use plana_core::math::Vec3;
use plana_core::string_id::StringId;
use plana_gameplay::game::GameTypes;
use plana_world::{Component, Reflect, Resource};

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

/// Toon showcase: what the player can choose from
#[derive(Clone, Debug, Reflect, Component)]
pub struct ToonLooks {
    pub lights: Vec<ToonLight>,
    pub views: Vec<ToonView>,
    pub moods: Vec<ToonMood>,
    pub poses: Vec<ToonPose>,
    /// Spawned with the mesh, skeleton and avatar of the chosen model
    pub character: PrefabPath,
    /// How fast the camera and the face follow a new choice
    #[field(default = 4.0)]
    pub follow_per_sec: f32,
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
    /// Of the slider, added to the side of the light
    #[field(transient, read_only)]
    pub light_turn: Degrees,
    /// `None` for the one that stands in the scene
    #[field(transient, read_only)]
    pub character: Option<MeshPath>,
}

impl ToonChoice {
    pub(super) fn choose_light(&mut self, light: u32) {
        self.light = light;
        self.light_turn = Degrees(0.0);
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<ToonLooks>();
    types.resource::<ToonChoice>();
}
