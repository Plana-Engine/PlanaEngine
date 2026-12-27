//! Components of the engine modules that are not ported and of the games, written by `generate_components.py` from
//! what the C++ engine says of them.
#![allow(clippy::all, clippy::pedantic, dead_code, unused_imports)]
use std::collections::BTreeMap;

use plana_anim::components::*;
use plana_core::json::Json;
use plana_core::math::*;
use plana_core::reflect::{FieldFilter, FieldValue};
use plana_core::string_id::StringId;
use plana_weather::Weather;
use plana_world::components::*;
use plana_world::entity::EntityRef;
use plana_world::world::World;
use plana_world::{Component, Reflect};

fn read<T: FieldValue>(text: &str) -> T {
    T::from_json(&Json::parse(text.as_bytes()).unwrap(), FieldFilter::All).unwrap()
}

use plana_core::asset_path::{
    AnimationClipPath, AnimationGraphPath, AvatarPath, BehaviorPath, ColorLutPath,
    LightProfilePath, MaterialPath, MeshPath, ParticleEffectPath, PrefabPath, ScenePath,
    SeaShorePath, SequencePath, SkeletonPath, SoundCuePath, SoundPath, TerrainPath, TexturePath,
    UiScreenPath, WaterFlowPath,
};
use plana_core::game_timer::GameTimer;
use plana_core::ui_control::UiControlValue;
pub mod choices {
    use plana_world::NamedEnum;
    #[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
    pub enum Key {
        #[default]
        KeyA,
        KeyB,
        KeyC,
        KeyD,
        KeyE,
        KeyF,
        KeyG,
        KeyH,
        KeyI,
        KeyJ,
        KeyK,
        KeyL,
        KeyM,
        KeyN,
        KeyO,
        KeyP,
        KeyQ,
        KeyR,
        KeyS,
        KeyT,
        KeyU,
        KeyV,
        KeyW,
        KeyX,
        KeyY,
        KeyZ,
        Digit0,
        Digit1,
        Digit2,
        Digit3,
        Digit4,
        Digit5,
        Digit6,
        Digit7,
        Digit8,
        Digit9,
        F1,
        F2,
        F3,
        F4,
        F5,
        F6,
        F7,
        F8,
        F9,
        F10,
        F11,
        F12,
        Space,
        Enter,
        Escape,
        Backspace,
        Tab,
        LeftShift,
        RightShift,
        LeftControl,
        RightControl,
        LeftAlt,
        RightAlt,
        Up,
        Down,
        Left,
        Right,
        Home,
        End,
        PageUp,
        PageDown,
        Insert,
        Delete,
        CapsLock,
        Minus,
        Equals,
        LeftBracket,
        RightBracket,
        Backslash,
        Semicolon,
        Apostrophe,
        Grave,
        Comma,
        Period,
        Slash,
        MouseLeft,
        MouseRight,
        MouseMiddle,
        MouseX1,
        MouseX2,
        GamepadSouth,
        GamepadEast,
        GamepadWest,
        GamepadNorth,
        GamepadLeftShoulder,
        GamepadRightShoulder,
        GamepadLeftStick,
        GamepadRightStick,
        GamepadStart,
        GamepadBack,
        GamepadLeftTrigger,
        GamepadRightTrigger,
        GamepadLeftStickUp,
        GamepadLeftStickDown,
        GamepadLeftStickLeft,
        GamepadLeftStickRight,
        GamepadDpadUp,
        GamepadDpadDown,
        GamepadDpadLeft,
        GamepadDpadRight,
        Numpad0,
        Numpad1,
        Numpad2,
        Numpad3,
        Numpad4,
        Numpad5,
        Numpad6,
        Numpad7,
        Numpad8,
        Numpad9,
        NumpadAdd,
        NumpadSubtract,
        NumpadMultiply,
        NumpadDivide,
        NumpadDecimal,
        Pause,
    }
    #[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
    pub enum Availability {
        #[default]
        Available,
        Disabled,
        Hidden,
    }
    #[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
    pub enum InputMode {
        #[default]
        Hold,
        Toggle,
    }
    #[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
    pub enum Phase {
        #[default]
        Free,
        Claimed,
        Occupied,
    }
    #[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
    pub enum BeamMethod {
        #[default]
        Raymarch,
        Analytic,
    }
    #[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
    pub enum ProbeMode {
        #[default]
        Camera,
        CameraOrProximity,
        Proximity,
        BodyForward,
        Manual,
    }
}

pub mod elements {
    use super::*;
    #[doc = "Material showcase: a unit to pick"]
    #[derive(Clone, Debug, Reflect)]
    pub struct AgedUnitItem {
        pub name_key: String,
        pub label_position: WorldPosition,
        pub current: bool,
    }
    #[doc = "UI showcase: a thing in the bag, as a screen shows it"]
    #[derive(Clone, Debug, Reflect)]
    pub struct BagItem {
        pub number: String,
        pub name_key: String,
        pub sort_key: String,
        pub count: u32,
        pub weight: String,
        pub selected: bool,
        #[doc = "Not selected"]
        pub resting: bool,
        pub label_position: WorldPosition,
    }
    #[doc = "UI showcase: a part that can be built"]
    #[derive(Clone, Debug, Reflect)]
    pub struct BenchPart {
        #[doc = "Its texts are the keys bench.<Name> and bench.<Name>.note"]
        pub name: StringId,
        #[doc = "In scrap"]
        pub cost: u32,
        pub stat: StringId,
        #[doc = "Added to the value"]
        pub amount: f32,
        #[doc = "How much stronger the light gets"]
        #[field(default = 1.0)]
        pub light_scale: f32,
        #[doc = "Where the camera looks, over the origin of the thing"]
        pub height_m: f32,
        #[field(default = 1.0)]
        pub distance_m: f32,
        pub yaw: f32,
        pub pitch: f32,
        pub built: bool,
    }
    #[doc = "UI showcase: a part in the list"]
    #[derive(Clone, Debug, Reflect)]
    pub struct BenchPartItem {
        pub name_key: String,
        pub cost: String,
        pub built: bool,
        pub for_sale: bool,
        pub current: bool,
    }
    #[doc = "UI showcase: a value of the thing on the bench"]
    #[derive(Clone, Debug, Reflect)]
    pub struct BenchStat {
        #[doc = "Its text is the key stat.<Name>"]
        pub name: StringId,
        #[doc = "Without any part, 0 to 1"]
        pub value: f32,
    }
    #[doc = "UI showcase: a value and what the chosen part adds"]
    #[derive(Clone, Debug, Reflect)]
    pub struct BenchStatItem {
        pub name_key: String,
        pub fill: String,
        pub after_fill: String,
        pub grows: bool,
    }
    #[doc = "Showcase: a place the camera films from"]
    #[derive(Clone, Debug, Reflect)]
    pub struct CameraView {
        #[doc = "Its text is the key camera_view.<Name>"]
        pub name: StringId,
        #[doc = "From the origin that the level sets"]
        pub eye: Vec3,
        pub look_at: Vec3,
        #[field(default = 35.0)]
        pub fov_y: f32,
    }
    #[doc = "Showcase: a view to pick"]
    #[derive(Clone, Debug, Reflect)]
    pub struct CameraViewItem {
        pub name_key: String,
        pub current: bool,
    }
    #[doc = "UI showcase: a drawer, as the screen shows it"]
    #[derive(Clone, Debug, Reflect)]
    pub struct DrawerItem {
        #[doc = "What a drag from it carries: its index"]
        pub payload: String,
        pub picture: String,
        pub count: u32,
        pub filled: bool,
        pub several: bool,
        pub selected: bool,
    }
    #[doc = "UI showcase: a cell of the board"]
    #[derive(Clone, Debug, Reflect)]
    pub struct FlapItem {
        pub key: String,
        #[doc = "The arg {digit} of its text"]
        pub digit: String,
        #[doc = "The falling flap: full, flat, full"]
        pub flap_scale: Vec2,
    }
    #[doc = "UI showcase: a voice line and the face that goes with it"]
    #[derive(Clone, Debug, Reflect)]
    pub struct HeroLine {
        #[doc = "Its title is the key line.<Name>, its text line.<hero>.<Name>"]
        pub name: StringId,
        #[doc = "Until the whole text is shown"]
        #[field(default = 3.0)]
        pub read_sec: f32,
        pub happy: f32,
        pub relaxed: f32,
        pub sad: f32,
        pub surprised: f32,
    }
    #[doc = "UI showcase: a skill in the tree"]
    #[derive(Clone, Debug, Reflect)]
    pub struct HeroSkill {
        #[doc = "Its texts are the keys skill.<Name> and skill.<Name>.note"]
        pub name: StringId,
        #[doc = "Picture icons/<Icon>"]
        pub icon: StringId,
        #[doc = "The skill that has to be learned first; empty = open from the start"]
        pub after: StringId,
        #[doc = "Middle of its button in the tree, in pixels"]
        pub place: Vec2,
        pub level: u32,
        #[field(default = 1)]
        pub max_level: u32,
    }
    #[doc = "UI showcase: a value of a hero"]
    #[derive(Clone, Debug, Reflect)]
    pub struct HeroStat {
        #[doc = "Its text is the key stat.<Name>, its picture icons/<Name>"]
        pub name: StringId,
        pub base: f32,
        pub per_level: f32,
        pub percent: bool,
    }
    #[doc = "The image one key or button shows in prompts"]
    #[derive(Clone, Debug, Reflect)]
    pub struct InputPromptImage {
        pub key: choices::Key,
        #[doc = "Cooked image key (engine:// or game://)"]
        pub image: String,
    }
    #[doc = "One affordance an interactable offers to interactors"]
    #[derive(Clone, Debug, Reflect)]
    pub struct InteractionActionItem {
        #[doc = "Name of the world action performed on completion (open, close, take, read)"]
        #[field(default = read("\"interact\""))]
        pub action: StringId,
        #[doc = "Localization string-table key shown while this option is selected"]
        pub prompt: String,
        #[doc = "Player input action that triggers this option"]
        #[field(default = read("\"interact\""))]
        pub input_action: StringId,
        #[doc = "Available, Disabled (shown with DisabledReason) or Hidden"]
        #[field(default = read("\"Available\""))]
        pub availability: choices::Availability,
        #[doc = "Localization string-table key shown when Availability is Disabled"]
        pub disabled_reason: String,
        #[doc = "Higher priority options sort ahead and are selected first"]
        pub priority: i32,
        #[doc = "Zero completes at once; above zero runs over fixed ticks"]
        #[field(at_least = 0.0)]
        pub duration_sec: f32,
        #[doc = "Hold requires keeping the input down; Toggle runs after one press"]
        #[field(default = read("\"Hold\""))]
        pub input_mode: choices::InputMode,
        #[doc = "When several interactors complete this action on the same tick, only the first gets it"]
        pub once_per_tick: bool,
        #[doc = "True rejects targets blocked by solid world geometry"]
        #[field(default = true)]
        pub requires_line_of_sight: bool,
        #[doc = "Optional slot in InteractableComponent::Slots claimed and occupied by this action"]
        pub slot: StringId,
    }
    #[doc = "Evaluated visible option on the focused interactable"]
    #[derive(Clone, Debug, Reflect)]
    pub struct InteractionOptionItem {
        pub action: StringId,
        pub slot: StringId,
        pub input_action: StringId,
        pub prompt: String,
        pub disabled_reason: String,
        pub availability: choices::Availability,
        pub priority: i32,
        #[field(at_least = 0.0)]
        pub duration_sec: f32,
        pub input_mode: choices::InputMode,
    }
    #[doc = "Per-interactor availability and prompt override for one action on the candidate target"]
    #[derive(Clone, Debug, Reflect)]
    pub struct InteractionOverrideItem {
        pub action: StringId,
        pub slot: StringId,
        pub availability: Option<choices::Availability>,
        pub prompt: String,
        pub disabled_reason: String,
    }
    #[doc = "One exclusive seat or station slot on an interactable"]
    #[derive(Clone, Debug, Reflect)]
    pub struct InteractionSlotItem {
        #[doc = "Slot identifier matched by actions and slot requests"]
        pub slot: StringId,
        #[doc = "Anchor offset in the interactable's local coordinates"]
        pub local_offset_m: Vec3,
        #[doc = "Anchor yaw relative to the interactable's forward direction"]
        pub local_yaw_deg: f32,
        #[doc = "True moves the slot to Occupied on completion until released; false frees it"]
        pub hold_after_complete: bool,
        #[doc = "Optional string-table key shown when another interactor holds this slot"]
        pub busy_reason: String,
    }
    #[doc = "Live reservation state of one slot on an interactable"]
    #[derive(Clone, Debug, Reflect)]
    pub struct InteractionSlotStateItem {
        pub slot: StringId,
        pub phase: choices::Phase,
        pub user: EntityRef,
    }
    #[doc = "Showcase: one scene of a level, such as its night"]
    #[derive(Clone, Debug, Reflect)]
    pub struct LevelVariant {
        pub title_key: String,
        pub scene: String,
    }
    #[doc = "UI showcase: a line of the results"]
    #[derive(Clone, Debug, Reflect)]
    pub struct ReportLine {
        #[doc = "Its text is the key report.<Name>"]
        pub name: StringId,
        pub amount: u32,
        pub record: bool,
    }
    #[doc = "UI showcase: a line of the results, as the screen shows it"]
    #[derive(Clone, Debug, Reflect)]
    pub struct ReportLineItem {
        pub name_key: String,
        pub amount: String,
        pub record: bool,
    }
    #[doc = "UI showcase: a piece of gear in the list"]
    #[derive(Clone, Debug, Reflect)]
    pub struct RosterGearItem {
        pub name_key: String,
        pub picture: String,
        #[doc = "Picture of the hero that holds it"]
        pub holder: String,
        pub held: bool,
        pub current: bool,
    }
    #[doc = "UI showcase: a hero in the list"]
    #[derive(Clone, Debug, Reflect)]
    pub struct RosterHeroItem {
        pub portrait: String,
        pub name_key: String,
        pub current: bool,
        pub other: bool,
    }
    #[doc = "UI showcase: a voice line in the list"]
    #[derive(Clone, Debug, Reflect)]
    pub struct RosterLineItem {
        pub name_key: String,
        pub current: bool,
    }
    #[doc = "UI showcase: the line from a skill to the one that opens it"]
    #[derive(Clone, Debug, Reflect)]
    pub struct RosterLinkItem {
        pub left: String,
        pub top: String,
        pub width: String,
        pub turn: f32,
        pub lit: bool,
    }
    #[doc = "UI showcase: a skill in the tree, as the screen places it"]
    #[derive(Clone, Debug, Reflect)]
    pub struct RosterSkillItem {
        pub left: String,
        pub top: String,
        pub icon: String,
        pub level: String,
        pub known: bool,
        pub open: bool,
        pub current: bool,
    }
    #[doc = "UI showcase: a star"]
    #[derive(Clone, Debug, Reflect)]
    pub struct RosterStarItem {
        pub lit: bool,
    }
    #[doc = "UI showcase: a value with what the gear adds"]
    #[derive(Clone, Debug, Reflect)]
    pub struct RosterStatItem {
        pub name_key: String,
        pub value: String,
        pub bonus: String,
        pub raised: bool,
    }
    #[doc = "UI showcase: a tab"]
    #[derive(Clone, Debug, Reflect)]
    pub struct RosterTabItem {
        pub name_key: String,
        pub current: bool,
        pub other: bool,
    }
    #[doc = "UI showcase: where the camera stands for a tab, seen from the hero"]
    #[derive(Clone, Debug, Reflect)]
    pub struct RosterView {
        pub tab: StringId,
        pub eye: Vec3,
        pub look_at: Vec3,
    }
    #[doc = "A save file the player has"]
    #[derive(Clone, Debug, Reflect)]
    pub struct SaveSlotItem {
        #[doc = "Save slot name"]
        pub slot: StringId,
        #[doc = "When the file was written: seconds since 1970-01-01 UTC"]
        pub written_unix_sec: i64,
    }
    #[doc = "UI showcase: a thing the scanner names, as the screen shows it"]
    #[derive(Clone, Debug, Reflect)]
    pub struct ScanTargetItem {
        pub name_key: String,
        pub distance: String,
        pub position: WorldPosition,
        #[doc = "A Node length"]
        pub frame_size: String,
        #[doc = "Half of it, to the left and up"]
        pub frame_offset: String,
        pub locked: bool,
    }
    #[doc = "UI showcase: a row of the board"]
    #[derive(Clone, Debug, Reflect)]
    pub struct ScheduleItem {
        pub digits: Vec<elements::FlapItem>,
        pub event: Vec<elements::FlapItem>,
        pub channel: Vec<elements::FlapItem>,
        pub remark: Vec<elements::FlapItem>,
    }
    #[doc = "Toon showcase: a character to pick"]
    #[derive(Clone, Debug, Reflect)]
    pub struct ToonCharacterItem {
        pub name: String,
        pub current: bool,
    }
    #[doc = "Toon showcase: a light, a view, a mood or a pose to pick"]
    #[derive(Clone, Debug, Reflect)]
    pub struct ToonChoiceItem {
        pub name_key: String,
        pub current: bool,
    }
    #[doc = "Toon showcase: a sun or moon with its sky"]
    #[derive(Clone, Debug, Reflect)]
    pub struct ToonLight {
        #[doc = "Its text is the key toon_light.<Name>"]
        pub name: StringId,
        #[doc = "Above the horizon"]
        #[field(default = 40.0)]
        pub height: f32,
        #[doc = "0 lights the character from the front, 90 from the right of the picture, 180 from behind"]
        #[field(default = 30.0)]
        pub side: f32,
        #[field(default = read("[1.0, 1.0, 1.0]"), linear_color)]
        pub color: Vec3,
        #[field(default = 90000.0)]
        pub illuminance_lux: f32,
        pub sky_texture_path: String,
        #[field(default = 10000.0)]
        pub sky_luminance_nits: f32,
        pub sky_yaw: f32,
        #[field(default = 14.0)]
        pub ev100: f32,
    }
    #[doc = "Toon showcase: what the eyes of the character tell, as in Expression"]
    #[derive(Clone, Debug, Reflect)]
    pub struct ToonMood {
        #[doc = "Its text is the key toon_mood.<Name>"]
        pub name: StringId,
        #[field(default = 1.0)]
        pub pupil_scale: f32,
        #[field(default = 1.0)]
        pub eye_catchlight_strength: f32,
        pub eye_tremble_strength: f32,
    }
    #[doc = "Toon showcase: how the character stands or moves"]
    #[derive(Clone, Debug, Reflect)]
    pub struct ToonPose {
        #[doc = "The state of the character's animation graph; its text is the key toon_pose.<Name>"]
        pub name: StringId,
        #[doc = "The air the character runs into, as in SpringBone"]
        pub headwind_strength: f32,
    }
    #[doc = "Toon showcase: where the camera stands"]
    #[derive(Clone, Debug, Reflect)]
    pub struct ToonView {
        #[doc = "Its text is the key toon_view.<Name>"]
        pub name: StringId,
        pub eye: Vec3,
        pub look_at: Vec3,
        #[field(default = 30.0)]
        pub fov_y: f32,
    }
    #[doc = "UI showcase: a page in the menu"]
    #[derive(Clone, Debug, Reflect)]
    pub struct UiPageItem {
        pub style_key: String,
        pub title_key: String,
        pub number: String,
        pub current: bool,
    }
    #[doc = "Weather showcase: a weather to pick"]
    #[derive(Clone, Debug, Reflect)]
    pub struct WeatherItem {
        pub name_key: String,
        pub current: bool,
    }
}

#[derive(Clone, Debug, Reflect)]
pub struct FogFog {
    pub enabled: bool,
    #[field(range(0.0, 10.0), slider(0.0, 0.2))]
    pub density_per_m: f32,
    #[field(range(0.0, 10.0), slider(0.0, 0.2))]
    pub height_density_per_m: f32,
    #[field(slider(-50.0, 50.0))]
    pub base_height_m: f64,
    #[field(default = 0.5, range(0.0, 100.0), slider(0.0, 2.0))]
    pub height_falloff_per_m: f32,
    #[field(default = read("[1.0, 1.0, 1.0]"), linear_color)]
    pub albedo: Vec3,
    #[field(default = 0.3, advanced, range(-0.95, 0.95))]
    pub anisotropy: f32,
    #[field(default = 1.0, range(0.0, 100.0), slider(0.0, 10.0))]
    pub sun_scatter_scale: f32,
    #[field(default = 1.0, advanced, range(0.0, 100.0), slider(0.0, 10.0))]
    pub local_light_scatter_scale: f32,
    #[field(advanced)]
    pub ambient_radiance_nits: Vec3,
    #[field(default = 64.0, range(1.0, 2000.0), slider(1.0, 500.0))]
    pub max_distance_m: f32,
    #[field(default = 8, advanced, range(4.0, 32.0))]
    pub froxel_tile_size_pixels: u32,
    #[field(default = 48, advanced, range(8.0, 256.0))]
    pub froxel_slices: u32,
    #[field(default = 0.85, advanced, range(0.0, 0.98))]
    pub temporal_blend: f32,
    pub spot_beams_enabled: bool,
    #[field(default = 8, advanced, range(0.0, 64.0))]
    pub beam_max_lights: u32,
    #[field(default = 24, advanced, range(4.0, 128.0))]
    pub beam_steps: u32,
    #[doc = "How beams are drawn: Analytic (default) or Raymarch (quality reference)"]
    #[field(default = read("\"Analytic\""), advanced)]
    pub beam_method: choices::BeamMethod,
}

#[derive(Clone, Debug, Reflect)]
pub struct PostProcessMotionBlur {
    pub enabled: bool,
    #[field(default = 0.5, range(0.0, 1.0))]
    pub shutter_fraction: f32,
    #[field(default = 24.0, advanced, range(1.0, 64.0))]
    pub max_radius_pixels: f32,
    #[field(default = 12, advanced, range(2.0, 32.0))]
    pub sample_count: u32,
}

#[derive(Clone, Debug, Reflect)]
pub struct PostProcessBloom {
    pub enabled: bool,
    #[field(default = 1.0, at_least = 0.0, slider(0.0, 4.0))]
    pub threshold_ratio: f32,
    #[field(default = 0.5, advanced, range(0.0, 1.0))]
    pub soft_knee_ratio: f32,
    #[field(default = 0.06, range(0.0, 4.0))]
    pub intensity_scale: f32,
    #[field(default = 0.7, range(0.0, 1.0))]
    pub scatter_fraction: f32,
    #[field(default = 5, advanced, range(1.0, 6.0))]
    pub mip_count: u32,
    #[field(advanced, range(0.0, 1.0))]
    pub diffusion_strength: f32,
    #[field(default = 0.8, advanced, range(0.0, 1.0))]
    pub diffusion_scatter_fraction: f32,
}

#[derive(Clone, Debug, Reflect)]
pub struct PostProcessColorGrading {
    pub enabled: bool,
    #[field(default = read("[1.0, 1.0, 1.0]"), linear_color)]
    pub shadow_tint: Vec3,
    #[field(default = read("[1.0, 1.0, 1.0]"), linear_color)]
    pub midtone_tint: Vec3,
    #[field(default = read("[1.0, 1.0, 1.0]"), linear_color)]
    pub highlight_tint: Vec3,
    #[field(default = 0.25, advanced, range(0.001, 0.499))]
    pub shadow_mid_pivot: f32,
    #[field(default = 0.65, advanced, range(0.5, 0.999))]
    pub mid_highlight_pivot: f32,
    #[field(default = 1.0, range(0.0, 4.0))]
    pub saturation: f32,
    #[field(default = 1.0, range(0.001, 4.0))]
    pub contrast: f32,
    #[field(default = 1.0, range(0.0, 1.0))]
    pub lut_strength: f32,
}

#[derive(Clone, Debug, Reflect)]
pub struct PostProcessAo {
    pub enabled: bool,
    #[field(default = 0.75, range(0.001, 8.0), slider(0.001, 3.0))]
    pub radius_m: f32,
    #[field(default = 0.6, advanced, range(0.001, 1.0))]
    pub falloff_range_fraction: f32,
    #[field(default = 1.6, range(0.5, 8.0))]
    pub power_exponent: f32,
    #[field(default = 4, advanced, range(1.0, 4.0))]
    pub slice_count: u32,
    #[field(default = 4, advanced, range(1.0, 8.0))]
    pub steps_per_slice: u32,
}

#[derive(Clone, Debug, Reflect)]
pub struct PostProcessScreenEffects {
    #[field(range(0.0, 1.0))]
    pub vignette_strength: f32,
    #[field(default = 0.4, range(0.0, 0.99))]
    pub vignette_start_fraction: f32,
    #[field(range(0.0, 1.0))]
    pub film_grain_strength: f32,
}

#[derive(Clone, Debug, Reflect)]
pub struct PostProcessVolumeMotionBlur {
    #[field(when_set = 0.5, range(0.0, 1.0))]
    pub shutter_fraction: Option<f32>,
}

#[derive(Clone, Debug, Reflect)]
pub struct PostProcessVolumeBloom {
    #[field(when_set = 1.0, at_least = 0.0, slider(0.0, 4.0))]
    pub threshold_ratio: Option<f32>,
    #[field(when_set = 0.5, advanced, range(0.0, 1.0))]
    pub soft_knee_ratio: Option<f32>,
    #[field(when_set = 0.06, range(0.0, 4.0))]
    pub intensity_scale: Option<f32>,
    #[field(when_set = 0.7, range(0.0, 1.0))]
    pub scatter_fraction: Option<f32>,
    #[field(advanced, range(0.0, 1.0))]
    pub diffusion_strength: Option<f32>,
    #[field(when_set = 0.8, advanced, range(0.0, 1.0))]
    pub diffusion_scatter_fraction: Option<f32>,
}

#[derive(Clone, Debug, Reflect)]
pub struct PostProcessVolumeColorGrading {
    #[field(when_set = read::<Vec3>("[1.0, 1.0, 1.0]"), linear_color)]
    pub shadow_tint: Option<Vec3>,
    #[field(when_set = read::<Vec3>("[1.0, 1.0, 1.0]"), linear_color)]
    pub midtone_tint: Option<Vec3>,
    #[field(when_set = read::<Vec3>("[1.0, 1.0, 1.0]"), linear_color)]
    pub highlight_tint: Option<Vec3>,
    #[field(when_set = 0.25, advanced, range(0.001, 0.499))]
    pub shadow_mid_pivot: Option<f32>,
    #[field(when_set = 0.65, advanced, range(0.5, 0.999))]
    pub mid_highlight_pivot: Option<f32>,
    #[field(when_set = 1.0, range(0.0, 4.0))]
    pub saturation: Option<f32>,
    #[field(when_set = 1.0, range(0.001, 4.0))]
    pub contrast: Option<f32>,
}

#[derive(Clone, Debug, Reflect)]
pub struct PostProcessVolumeAo {
    #[field(when_set = 0.75, range(0.001, 8.0), slider(0.001, 3.0))]
    pub radius_m: Option<f32>,
    #[field(when_set = 1.6, range(0.5, 8.0))]
    pub power_exponent: Option<f32>,
}

#[derive(Clone, Debug, Reflect)]
pub struct PostProcessVolumeScreenEffects {
    #[field(range(0.0, 1.0))]
    pub vignette_strength: Option<f32>,
    #[field(when_set = 0.4, range(0.0, 0.99))]
    pub vignette_start_fraction: Option<f32>,
    #[field(range(0.0, 1.0))]
    pub film_grain_strength: Option<f32>,
}

#[derive(Clone, Debug, Reflect)]
pub struct SkyColorsHighSun {
    #[field(default = read("[1.0, 1.0, 1.0]"), range(0.0, 8.0))]
    pub zenith_factor: Vec3,
    #[field(default = read("[1.0, 1.0, 1.0]"), range(0.0, 8.0))]
    pub horizon_factor: Vec3,
    #[field(default = read("[1.0, 1.0, 1.0]"), range(0.0, 8.0))]
    pub toward_sun_factor: Vec3,
    #[field(default = read("[1.0, 1.0, 1.0]"), range(0.0, 8.0))]
    pub sunlight_factor: Vec3,
}

#[derive(Clone, Debug, Reflect)]
pub struct SkyColorsLowSun {
    #[field(default = read("[1.0, 1.0, 1.0]"), range(0.0, 8.0))]
    pub zenith_factor: Vec3,
    #[field(default = read("[1.0, 1.0, 1.0]"), range(0.0, 8.0))]
    pub horizon_factor: Vec3,
    #[field(default = read("[1.0, 1.0, 1.0]"), range(0.0, 8.0))]
    pub toward_sun_factor: Vec3,
    #[field(default = read("[1.0, 1.0, 1.0]"), range(0.0, 8.0))]
    pub sunlight_factor: Vec3,
}

#[derive(Clone, Debug, Reflect)]
pub struct SkyColorsSetSun {
    #[field(default = read("[1.0, 1.0, 1.0]"), range(0.0, 8.0))]
    pub zenith_factor: Vec3,
    #[field(default = read("[1.0, 1.0, 1.0]"), range(0.0, 8.0))]
    pub horizon_factor: Vec3,
    #[field(default = read("[1.0, 1.0, 1.0]"), range(0.0, 8.0))]
    pub toward_sun_factor: Vec3,
    #[field(default = read("[1.0, 1.0, 1.0]"), range(0.0, 8.0))]
    pub sunlight_factor: Vec3,
}

#[derive(Clone, Debug, Reflect)]
pub struct ToonSkin {
    #[doc = "Color of the shine, multiplied with the shine of the light. White leaves it as it is."]
    #[field(default = read("[1.0, 1.0, 1.0]"), linear_color)]
    pub highlight_tint: Vec3,
    #[doc = "Color of the lit side, multiplied with the surface's own color. White leaves it as it is."]
    #[field(default = read("[1.0, 1.0, 1.0]"), linear_color)]
    pub base_tint: Vec3,
    #[doc = "Color of the shade next to the light, multiplied with the surface's own color."]
    #[field(default = read("[0.88, 0.66, 0.66]"), linear_color)]
    pub first_shade_tint: Vec3,
    #[doc = "Color of the darkest shade, farthest from the light, multiplied with the surface's own color."]
    #[field(default = read("[0.7, 0.5, 0.56]"), linear_color)]
    pub second_shade_tint: Vec3,
    #[doc = "How much of the surface is in shade. 0.5 puts the edge halfway round from the light."]
    #[field(default = 0.5, advanced, range(0.0, 1.0))]
    pub first_shade_amount_ratio: f32,
    #[doc = "How soft the edge of the shade is. Near 0 cuts it sharp, as in cel animation."]
    #[field(default = 0.035, advanced, range(0.0, 1.0), slider(0.0, 0.3))]
    pub first_shade_softness_ratio: f32,
    #[doc = "How much of the surface is in the darkest shade. 0 turns it off."]
    #[field(default = 0.14, advanced, range(0.0, 1.0))]
    pub second_shade_amount_ratio: f32,
    #[doc = "How soft the edge of the darkest shade is."]
    #[field(default = 0.1, advanced, range(0.0, 1.0), slider(0.0, 0.3))]
    pub second_shade_softness_ratio: f32,
}

#[derive(Clone, Debug, Reflect)]
pub struct ToonHair {
    #[doc = "Color of the shine, multiplied with the shine of the light. White leaves it as it is."]
    #[field(default = read("[1.0, 1.0, 1.0]"), linear_color)]
    pub highlight_tint: Vec3,
    #[doc = "Color of the lit side, multiplied with the surface's own color. White leaves it as it is."]
    #[field(default = read("[1.0, 1.0, 1.0]"), linear_color)]
    pub base_tint: Vec3,
    #[doc = "Color of the shade next to the light, multiplied with the surface's own color."]
    #[field(default = read("[0.62, 0.56, 0.7]"), linear_color)]
    pub first_shade_tint: Vec3,
    #[doc = "Color of the darkest shade, farthest from the light, multiplied with the surface's own color."]
    #[field(default = read("[0.42, 0.38, 0.54]"), linear_color)]
    pub second_shade_tint: Vec3,
    #[doc = "How much of the surface is in shade. 0.5 puts the edge halfway round from the light."]
    #[field(default = 0.48, advanced, range(0.0, 1.0))]
    pub first_shade_amount_ratio: f32,
    #[doc = "How soft the edge of the shade is. Near 0 cuts it sharp, as in cel animation."]
    #[field(default = 0.06, advanced, range(0.0, 1.0), slider(0.0, 0.3))]
    pub first_shade_softness_ratio: f32,
    #[doc = "How much of the surface is in the darkest shade. 0 turns it off."]
    #[field(default = 0.16, advanced, range(0.0, 1.0))]
    pub second_shade_amount_ratio: f32,
    #[doc = "How soft the edge of the darkest shade is."]
    #[field(default = 0.12, advanced, range(0.0, 1.0), slider(0.0, 0.3))]
    pub second_shade_softness_ratio: f32,
}

#[derive(Clone, Debug, Reflect)]
pub struct ToonCloth {
    #[doc = "Color of the shine, multiplied with the shine of the light. White leaves it as it is."]
    #[field(default = read("[1.0, 1.0, 1.0]"), linear_color)]
    pub highlight_tint: Vec3,
    #[doc = "Color of the lit side, multiplied with the surface's own color. White leaves it as it is."]
    #[field(default = read("[1.0, 1.0, 1.0]"), linear_color)]
    pub base_tint: Vec3,
    #[doc = "Color of the shade next to the light, multiplied with the surface's own color."]
    #[field(default = read("[0.6, 0.58, 0.72]"), linear_color)]
    pub first_shade_tint: Vec3,
    #[doc = "Color of the darkest shade, farthest from the light, multiplied with the surface's own color."]
    #[field(default = read("[0.4, 0.38, 0.55]"), linear_color)]
    pub second_shade_tint: Vec3,
    #[doc = "How much of the surface is in shade. 0.5 puts the edge halfway round from the light."]
    #[field(default = 0.5, advanced, range(0.0, 1.0))]
    pub first_shade_amount_ratio: f32,
    #[doc = "How soft the edge of the shade is. Near 0 cuts it sharp, as in cel animation."]
    #[field(default = 0.045, advanced, range(0.0, 1.0), slider(0.0, 0.3))]
    pub first_shade_softness_ratio: f32,
    #[doc = "How much of the surface is in the darkest shade. 0 turns it off."]
    #[field(default = 0.18, advanced, range(0.0, 1.0))]
    pub second_shade_amount_ratio: f32,
    #[doc = "How soft the edge of the darkest shade is."]
    #[field(default = 0.1, advanced, range(0.0, 1.0), slider(0.0, 0.3))]
    pub second_shade_softness_ratio: f32,
}

#[derive(Clone, Debug, Reflect)]
pub struct ToonMetal {
    #[doc = "Color of the shine, multiplied with the shine of the light. White leaves it as it is."]
    #[field(default = read("[1.0, 1.0, 1.0]"), linear_color)]
    pub highlight_tint: Vec3,
    #[doc = "Color of the lit side, multiplied with the surface's own color. White leaves it as it is."]
    #[field(default = read("[1.0, 1.0, 1.0]"), linear_color)]
    pub base_tint: Vec3,
    #[doc = "Color of the shade next to the light, multiplied with the surface's own color."]
    #[field(default = read("[0.56, 0.56, 0.68]"), linear_color)]
    pub first_shade_tint: Vec3,
    #[doc = "Color of the darkest shade, farthest from the light, multiplied with the surface's own color."]
    #[field(default = read("[0.36, 0.36, 0.5]"), linear_color)]
    pub second_shade_tint: Vec3,
    #[doc = "How much of the surface is in shade. 0.5 puts the edge halfway round from the light."]
    #[field(default = 0.48, advanced, range(0.0, 1.0))]
    pub first_shade_amount_ratio: f32,
    #[doc = "How soft the edge of the shade is. Near 0 cuts it sharp, as in cel animation."]
    #[field(default = 0.025, advanced, range(0.0, 1.0), slider(0.0, 0.3))]
    pub first_shade_softness_ratio: f32,
    #[doc = "How much of the surface is in the darkest shade. 0 turns it off."]
    #[field(default = 0.18, advanced, range(0.0, 1.0))]
    pub second_shade_amount_ratio: f32,
    #[doc = "How soft the edge of the darkest shade is."]
    #[field(default = 0.06, advanced, range(0.0, 1.0), slider(0.0, 0.3))]
    pub second_shade_softness_ratio: f32,
}

#[derive(Clone, Debug, Reflect)]
pub struct ToonOther {
    #[doc = "Color of the shine, multiplied with the shine of the light. White leaves it as it is."]
    #[field(default = read("[1.0, 1.0, 1.0]"), linear_color)]
    pub highlight_tint: Vec3,
    #[doc = "Color of the lit side, multiplied with the surface's own color. White leaves it as it is."]
    #[field(default = read("[1.0, 1.0, 1.0]"), linear_color)]
    pub base_tint: Vec3,
    #[doc = "Color of the shade next to the light, multiplied with the surface's own color."]
    #[field(default = read("[0.6, 0.58, 0.72]"), linear_color)]
    pub first_shade_tint: Vec3,
    #[doc = "Color of the darkest shade, farthest from the light, multiplied with the surface's own color."]
    #[field(default = read("[0.4, 0.38, 0.55]"), linear_color)]
    pub second_shade_tint: Vec3,
    #[doc = "How much of the surface is in shade. 0.5 puts the edge halfway round from the light."]
    #[field(default = 0.5, advanced, range(0.0, 1.0))]
    pub first_shade_amount_ratio: f32,
    #[doc = "How soft the edge of the shade is. Near 0 cuts it sharp, as in cel animation."]
    #[field(default = 0.045, advanced, range(0.0, 1.0), slider(0.0, 0.3))]
    pub first_shade_softness_ratio: f32,
    #[doc = "How much of the surface is in the darkest shade. 0 turns it off."]
    #[field(default = 0.18, advanced, range(0.0, 1.0))]
    pub second_shade_amount_ratio: f32,
    #[doc = "How soft the edge of the darkest shade is."]
    #[field(default = 0.1, advanced, range(0.0, 1.0), slider(0.0, 0.3))]
    pub second_shade_softness_ratio: f32,
}

#[derive(Clone, Debug, Reflect)]
pub struct ToonOutline {
    #[doc = "Draws a line around the character."]
    #[field(default = true)]
    pub enabled: bool,
    #[doc = "How thick the line is, in pixels of a 1080p picture. The line stops growing at Max Width, so raise both when a thicker line does not show."]
    #[field(default = 1.6, range(0.0, 32.0), slider(0.0, 5.0))]
    pub width_pixels: f32,
    #[doc = "The thickest the line gets on the character itself, in meters. It keeps a far character from being drawn all in line."]
    #[field(default = 0.004, at_least = 0.0, slider(0.0, 0.02))]
    pub max_width_m: f32,
    #[doc = "Color the line takes on. The line is a darker version of the surface it surrounds, multiplied by this."]
    #[field(default = read("[0.28, 0.22, 0.26]"), linear_color)]
    pub tint: Vec3,
    #[doc = "Distance from the camera where the line starts to thin out."]
    #[field(default = 14.0, advanced, at_least = 0.0, slider(0.0, 50.0))]
    pub fade_start_m: f32,
    #[doc = "Distance over which the line thins out to nothing."]
    #[field(default = 24.0, advanced, at_least = 0.01, slider(0.01, 50.0))]
    pub fade_length_m: f32,
    #[doc = "Pushes the line behind the surface, so that it does not show inside the face or the clothes."]
    #[field(default = 0.0006, advanced, range(0.0, 0.05), slider(0.0, 0.005))]
    pub depth_bias_ndc: f32,
    #[doc = "How much the line only grows sideways on the screen: 0 grows toward the camera too, 1 not at all."]
    #[field(default = 0.6, advanced, range(0.0, 1.0))]
    pub flatten_view_z_blend: f32,
}

#[derive(Clone, Debug, Reflect)]
pub struct ToonRim {
    #[doc = "Draws a bright edge along the character."]
    #[field(default = true)]
    pub enabled: bool,
    #[doc = "How bright the edge is."]
    #[field(default = 0.55, at_least = 0.0, slider(0.0, 3.0))]
    pub strength: f32,
    #[doc = "How wide the edge is, in pixels of a 1080p picture."]
    #[field(default = 3.5, range(0.0, 64.0), slider(0.0, 12.0))]
    pub width_pixels: f32,
    #[doc = "Color of the edge."]
    #[field(default = read("[1.0, 0.97, 0.92]"), linear_color)]
    pub color: Vec3,
    #[doc = "How much of the edge is left on the side away from the light."]
    #[field(default = 0.35, advanced, range(0.0, 1.0))]
    pub shadow_side_scale: f32,
    #[doc = "How much the edge keeps to the side the light comes from."]
    #[field(default = 1.0, advanced, range(0.0, 1.0))]
    pub light_facing_blend: f32,
    #[doc = "How much of the edge black surfaces show. Lower it when black clothes look gray at the edge."]
    #[field(default = 1.0, advanced, range(0.0, 1.0))]
    pub black_surface_scale: f32,
    #[doc = "Darkens the edge where the light does not reach it."]
    #[field(default = 0.12, advanced, range(0.0, 1.0))]
    pub dark_strength: f32,
    #[doc = "Higher keeps the edge closer to the outline."]
    #[field(default = 2.0, advanced, range(0.25, 16.0))]
    pub fresnel_exponent: f32,
    #[doc = "How far behind the character the background must be for the edge to show."]
    #[field(default = 0.06, advanced, at_least = 0.001, slider(0.001, 0.5))]
    pub depth_threshold_m: f32,
}

#[derive(Clone, Debug, Reflect)]
pub struct ToonLight {
    #[doc = "Brightness of the sun and moon on characters."]
    #[field(default = 1.0, at_least = 0.0, slider(0.0, 2.0))]
    pub direct_scale: f32,
    #[doc = "Brightness of the sky and the surroundings on characters. Raise it to lift dark shadows."]
    #[field(default = 1.0, at_least = 0.0, slider(0.0, 2.0))]
    pub ambient_scale: f32,
    #[doc = "How much the shade takes the color of the sky instead of the sun's, so that it follows the time of day."]
    #[field(range(0.0, 1.0))]
    pub shade_sky_color_blend: f32,
    #[doc = "How much skin keeps its warm color under blue light such as moonlight."]
    #[field(advanced, range(0.0, 1.0))]
    pub skin_warming_ratio: f32,
    #[doc = "Most light a character takes, as a share of what shows as white. Lower it when faces wash out."]
    #[field(default = 1.0, advanced, at_least = 0.001, slider(0.1, 2.0))]
    pub max_ratio: f32,
    #[doc = "Least light a shadow keeps."]
    #[field(advanced, at_least = 0.0, slider(0.0, 1.0))]
    pub min_shadow_ratio: f32,
    #[doc = "How bright the side away from the light may get, as a share of the shade colors."]
    #[field(default = 0.35, advanced, range(0.0, 1.0))]
    pub far_side_shadow_ratio: f32,
    #[doc = "How dark creases and corners get."]
    #[field(default = 0.5, advanced, range(0.0, 1.0))]
    pub screen_ao_strength: f32,
    #[doc = "How much overlapping lamps leave a character only as bright as the brightest of them."]
    #[field(default = 0.8, advanced, range(0.0, 1.0))]
    pub local_value_preserve_blend: f32,
    #[doc = "How evenly the surroundings light a character from every side."]
    #[field(default = 0.75, advanced, range(0.0, 1.0))]
    pub ibl_flatten_blend: f32,
    #[doc = "How much the light of the surroundings comes from the camera's side."]
    #[field(default = 0.35, advanced, range(0.0, 1.0))]
    pub indirect_camera_pull_blend: f32,
    #[doc = "How much the surroundings light the head as if it were a ball."]
    #[field(default = 1.0, advanced, range(0.0, 1.0))]
    pub indirect_head_spherical_blend: f32,
    #[doc = "Most color the surroundings may give clothes and hair."]
    #[field(default = 0.45, advanced, range(0.0, 1.0))]
    pub indirect_max_saturation: f32,
    #[doc = "Most color the surroundings may give skin."]
    #[field(default = 0.6, advanced, range(0.0, 1.0))]
    pub indirect_skin_saturation: f32,
    #[doc = "Least brightness the surroundings give, as a share of their average."]
    #[field(default = 0.6, advanced, range(0.0, 1.0))]
    pub indirect_min_value_ratio: f32,
    #[doc = "Most brightness the surroundings give, as a share of their average."]
    #[field(default = 1.25, advanced, at_least = 1.0, slider(1.0, 4.0))]
    pub indirect_max_value_ratio: f32,
}

#[derive(Clone, Debug, Reflect)]
pub struct ToonHairShine {
    #[doc = "Brightness of the shine band on the hair."]
    #[field(default = 0.2, at_least = 0.0, slider(0.0, 1.0))]
    pub strength: f32,
    #[doc = "Higher makes the shine band thinner and sharper."]
    #[field(default = 220.0, at_least = 1.0, slider(1.0, 500.0))]
    pub exponent: f32,
    #[doc = "Moves the shine band along the hair."]
    #[field(default = 0.12, slider(-0.5, 0.5))]
    pub shift_ratio: f32,
    #[doc = "How far the shine band splits into pointed teeth along the strands."]
    #[field(range(0.0, 1.0))]
    pub strand_split: f32,
    #[doc = "How strongly fine strands show in the shine."]
    #[field(range(0.0, 1.0))]
    pub fine_strand_strength: f32,
    #[doc = "Brightness of the wide, soft second band in the hair's own color."]
    #[field(default = 0.06, advanced, at_least = 0.0, slider(0.0, 1.0))]
    pub secondary_strength: f32,
    #[doc = "Higher makes the second band thinner."]
    #[field(default = 40.0, advanced, at_least = 1.0, slider(1.0, 200.0))]
    pub secondary_exponent: f32,
    #[doc = "Moves the second band along the hair."]
    #[field(default = -0.18, advanced, slider(-0.5, 0.5))]
    pub secondary_shift_ratio: f32,
    #[doc = "How much the shine follows a ball around the head instead of each lock."]
    #[field(default = 0.65, advanced, range(0.0, 1.0))]
    pub spherical_blend: f32,
    #[doc = "How much the shade on the hair follows a ball around the head instead of each lock."]
    #[field(advanced, range(0.0, 1.0))]
    pub shade_spherical_blend: f32,
    #[doc = "How much the shine stays in place when the camera moves."]
    #[field(default = 0.3, advanced, range(0.0, 1.0))]
    pub view_lock_blend: f32,
}

#[derive(Clone, Debug, Reflect)]
pub struct ToonShine {
    #[doc = "Brightness of highlights on skin, cloth and metal."]
    #[field(default = 0.85, at_least = 0.0, slider(0.0, 2.0))]
    pub specular_strength: f32,
    #[doc = "How strongly metal shows its painted reflection."]
    #[field(default = 0.65, range(0.0, 1.0))]
    pub mat_cap_strength: f32,
    #[doc = "Soft glow on the edges of cloth whose material turns Fabric Sheen on."]
    #[field(default = 0.35, range(0.0, 2.0))]
    pub fabric_sheen_strength: f32,
    #[doc = "How far cloth takes its feel from its roughness: rough wool gets a soft shade, smooth leather reflects."]
    #[field(range(0.0, 1.0))]
    pub fabric_roughness_look_blend: f32,
    #[doc = "Light that cloth fibers return whatever their color, so that black cloth keeps its form."]
    #[field(advanced, range(0.0, 1.0))]
    pub fabric_fiber_ratio: f32,
    #[doc = "How much of the metal's reflection is left in shadow."]
    #[field(default = 0.55, advanced, range(0.0, 1.0))]
    pub mat_cap_shadow_scale: f32,
    #[doc = "Darkens the edges of that cloth."]
    #[field(default = 0.25, advanced, range(0.0, 1.0))]
    pub fabric_rim_darkening_strength: f32,
}

#[derive(Clone, Debug, Reflect)]
pub struct ToonEyes {
    #[doc = "Brightness of the light spot in the eyes."]
    #[field(default = 1.4, at_least = 0.0, slider(0.0, 4.0))]
    pub highlight_strength: f32,
    #[doc = "How bright the eyes stay when the face is in shadow."]
    #[field(default = 0.72, range(0.0, 1.0))]
    pub always_lit_ratio: f32,
    #[doc = "How far the eyes are built up of layers as in Japanese animation: the shade of the lid, a deep pupil and light gathered in the iris."]
    #[field(range(0.0, 1.0))]
    pub layers_blend: f32,
    #[doc = "Higher makes the light spot smaller."]
    #[field(default = 180.0, advanced, at_least = 1.0, slider(1.0, 500.0))]
    pub highlight_exponent: f32,
    #[doc = "How deep the iris seems to lie in the eye, for materials that turn Eye Parallax on."]
    #[field(default = 0.012, advanced, range(-0.25, 0.25), slider(-0.05, 0.05))]
    pub parallax_depth_uv: f32,
}

#[derive(Clone, Debug, Reflect)]
pub struct ToonEyesThroughHair {
    #[doc = "Shows the eyes and brows faintly through the hair in front of them."]
    #[field(default = true)]
    pub enabled: bool,
    #[doc = "How clearly brows, eyelashes and the eye line show through."]
    #[field(default = 0.45, range(0.0, 1.0))]
    pub brow_opacity: f32,
    #[doc = "How clearly the eyes show through."]
    #[field(default = 0.2, range(0.0, 1.0))]
    pub eye_opacity: f32,
    #[doc = "Hair farther in front of the eyes than this hides them."]
    #[field(default = 0.18, advanced, range(0.01, 2.0))]
    pub max_depth_m: f32,
    #[doc = "How far the face may turn sideways before the eyes stop showing through."]
    #[field(default = 70.0, advanced, range(5.0, 90.0))]
    pub horizontal_angle_deg: f32,
    #[doc = "How far the face may tilt up or down before the eyes stop showing through."]
    #[field(default = 45.0, advanced, range(5.0, 90.0))]
    pub vertical_angle_deg: f32,
}

#[derive(Clone, Debug, Reflect)]
pub struct ToonBangsShadow {
    #[doc = "Draws the shadow the bangs cast on the face."]
    #[field(default = true)]
    pub enabled: bool,
    #[doc = "How dark that shadow is."]
    #[field(default = 0.55, range(0.0, 1.0))]
    pub strength: f32,
    #[doc = "How far the shadow reaches from the hair, in pixels of a 1080p picture."]
    #[field(default = 7.0, range(0.0, 64.0), slider(0.0, 24.0))]
    pub offset_pixels: f32,
    #[doc = "Hair farther in front of the face than this casts no such shadow."]
    #[field(default = 0.12, advanced, at_least = 0.001, slider(0.001, 0.5))]
    pub max_depth_m: f32,
}

#[derive(Clone, Debug, Reflect)]
pub struct ToonFace {
    #[doc = "How soft the edge of the shadow on the face is, for faces with a shadow map (face_sdf)."]
    #[field(default = 0.04, range(0.0, 1.0), slider(0.0, 0.3))]
    pub sdf_softness_ratio: f32,
    #[doc = "How strong the drawn line of the nose is, for faces whose map holds one."]
    #[field(default = 0.45, range(0.0, 1.0))]
    pub nose_line_strength: f32,
    #[doc = "How much a face without a shadow map is shaded as a ball, which hides bumps."]
    #[field(default = 0.8, advanced, range(0.0, 1.0))]
    pub spherical_normal_blend: f32,
    #[doc = "Height of the middle of the face above the head bone."]
    #[field(default = 0.085, advanced, slider(-0.2, 0.3))]
    pub center_height_m: f32,
    #[doc = "Size of the face, from its middle to its edge."]
    #[field(default = 0.13, advanced, at_least = 0.001, slider(0.05, 0.4))]
    pub radius_m: f32,
}

#[derive(Clone, Debug, Reflect)]
pub struct ToonSkinGlow {
    #[doc = "How much light seems to glow through the skin where a shadow begins."]
    #[field(default = 0.22, at_least = 0.0, slider(0.0, 1.0))]
    pub strength: f32,
    #[doc = "Color of that glow."]
    #[field(default = read("[1.0, 0.42, 0.3]"), linear_color)]
    pub tint: Vec3,
}

#[doc = "Material showcase: ages the layered materials of its children"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Transform))]
pub struct AgedUnit {
    #[doc = "Place in the row, from 0"]
    pub order: u32,
    #[doc = "Its texts are the keys aged_unit.<Name> and .note"]
    pub name: StringId,
    pub label_offset_m: Vec3,
    #[doc = "x wetness, y dirt, z wear, each 0 to 1, that the unit starts with"]
    pub aging: Vec3,
    #[doc = "How fast the surfaces follow the sliders"]
    #[field(default = 3.0)]
    pub follow_per_sec: f32,
    #[field(transient)]
    pub placed: bool,
    #[field(transient)]
    pub goal: Vec3,
    #[field(transient)]
    pub shown: Vec3,
}

#[doc = "UI showcase: the bag"]
#[derive(Clone, Debug, Reflect, Component)]
pub struct Bag {
    pub limit_kg: f32,
}

#[doc = "UI showcase: a thing the player carries"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Transform))]
pub struct BagItem {
    #[doc = "Place in the list, from 0"]
    pub order: u32,
    #[doc = "Its texts are the keys item.<Kind> and item.<Kind>.note"]
    pub kind: StringId,
    #[doc = "Its text is the key sort.<Sort>"]
    pub sort: StringId,
    #[field(default = 1)]
    pub count: u32,
    #[doc = "Of one"]
    pub weight_kg: f32,
    #[doc = "Where its name is shown, from the thing itself"]
    pub label_offset_m: Vec3,
}

#[doc = "UI showcase: a camera that moves to the chosen part"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Camera))]
pub struct BenchCamera {
    #[doc = "How far right of the middle the part is, for each meter of distance"]
    pub side_ratio: f32,
    #[field(default = 3.0)]
    pub follow_per_sec: f32,
    #[doc = "The first time it does not travel"]
    pub placed: bool,
}

#[doc = "UI showcase: a light that grows with the parts that are built"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(PointLight))]
pub struct BenchLight {
    #[doc = "Without any part"]
    pub intensity_lm: f32,
    #[field(default = 2.0)]
    pub follow_per_sec: f32,
}

#[doc = "Showcase: hands its entity to physics after a time"]
#[derive(Clone, Debug, Reflect, Component)]
pub struct BreakAway {
    pub delay_sec: f32,
    #[doc = "Spawned where the loose piece hits something"]
    pub dust: PrefabPath,
    #[doc = "Effect the entity's ParticleEffect plays once it is loose"]
    pub trail: ParticleEffectPath,
    #[doc = "Losing this much speed in one tick counts as a hit"]
    #[field(default = 2.5)]
    pub dust_slowdown_mps: f32,
    #[doc = "Most hits that throw up dust"]
    #[field(default = 2)]
    pub dust_puffs: u32,
    #[field(read_only)]
    pub age_sec: f32,
    #[field(read_only)]
    pub speed_mps: f32,
    #[field(read_only)]
    pub loose: bool,
}

#[doc = "Lets the camera shake when the game sends a CameraShakeRequest (hits, explosions, footsteps of something big). Only the drawn view moves: the camera's Transform and what the game reads from it stay still"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Camera))]
pub struct CameraShake {
    #[doc = "How far a full shake moves the view sideways and up"]
    #[field(default = 0.08, at_least = 0.0)]
    pub max_offset_m: f32,
    #[doc = "How far a full shake turns the view; 0 for a flat 2D view"]
    #[field(default = 1.5, range(0.0, 45.0))]
    pub max_angle_deg: f32,
    #[doc = "How fast the view swings back and forth"]
    #[field(default = 9.0, at_least = 0.0)]
    pub frequency_hz: f32,
    #[doc = "Seconds a full shake takes to end; a weaker one ends sooner"]
    #[field(default = 0.6, at_least = 0.0)]
    pub fade_out_sec: f32,
}

#[doc = "The shake a camera is in, now and one tick ago (runtime only)"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(runtime_of = CameraShake)]
pub struct CameraShakeRuntime {
    pub strength_fraction: f32,
    pub elapsed_sec: f64,
    pub previous_strength_fraction: f32,
    pub previous_elapsed_sec: f64,
}

#[doc = "Showcase: one film shot, which drives the camera until the next one"]
#[derive(Clone, Debug, Reflect, Component)]
pub struct CameraShot {
    #[field(default = read("\"00000000-0000-0000-0000-000000000000\""))]
    pub camera: EntityRef,
    pub start_sec: f32,
    #[field(default = 1.0)]
    pub duration_sec: f32,
    pub from_m: Vec3,
    pub to_m: Vec3,
    pub look_from_m: Vec3,
    pub look_to_m: Vec3,
    #[field(default = 40.0)]
    pub fov_from_deg: f32,
    #[field(default = 40.0)]
    pub fov_to_deg: f32,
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
    #[field(read_only)]
    pub age_sec: f32,
}

#[doc = "Hanging cloth carried from tick to tick (runtime only, stepped by cloth.simulate)"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(runtime_of = SkinnedMesh)]
pub struct ClothRuntime {
    pub teleport_serial: u32,
}

#[doc = "Despawns the entity and its children when the game leaves a flow state"]
#[derive(Clone, Debug, Reflect, Component)]
pub struct DespawnOnExit {
    #[doc = "Game state or pause (a name from GameState.States or PauseStates) whose end removes the entity"]
    pub state: StringId,
}

#[doc = "Showcase: removes its entity after a time"]
#[derive(Clone, Debug, Reflect, Component)]
pub struct Expire {
    #[field(default = 1.0)]
    pub remaining_sec: f32,
}

#[doc = "Showcase: opens a screen over the film and plays it again when it ends"]
#[derive(Clone, Debug, Reflect, Component)]
pub struct FilmLoop {
    pub scene: ScenePath,
    pub screen: UiScreenPath,
    #[field(default = 10.0)]
    pub end_sec: f32,
    #[field(read_only)]
    pub age_sec: f32,
    #[field(read_only)]
    pub opened: bool,
    #[field(read_only)]
    pub ended: bool,
}

#[doc = "First-person camera at the target character's eyes, turned by the look input."]
#[derive(Clone, Debug, Reflect, Component)]
#[component(root_only, requires(Camera, Transform))]
pub struct FirstPersonCamera {
    #[field(default = true)]
    pub enabled: bool,
    #[doc = "Player slot whose controlled character the camera rides on while Target is unset"]
    pub follow_player_slot: u32,
    #[doc = "Uuid of a character to ride on instead of the player's character (cutscene, spectating)"]
    #[field(default = read("\"00000000-0000-0000-0000-000000000000\""))]
    pub target: EntityRef,
    #[field(default = read("[0.0, 1.6, 0.0]"))]
    pub eye_offset_m: Vec3,
    pub start_yaw_deg: f32,
    pub start_pitch_deg: f32,
    #[field(default = -85.0, range(-90.0, 0.0))]
    pub pitch_min_deg: f32,
    #[field(default = 85.0, range(0.0, 90.0))]
    pub pitch_max_deg: f32,
    #[field(default = 0.22, at_least = 0.0)]
    pub look_sensitivity_deg_per_unit: f32,
    #[field(default = 75.0, range(20.0, 130.0))]
    pub fov_deg: f32,
}

#[doc = "Look direction the first-person rig computed (runtime only)"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(runtime_of = FirstPersonCamera)]
pub struct FirstPersonCameraRuntime {
    pub yaw_deg: f32,
    pub pitch_deg: f32,
    #[field(default = read("\"00000000-0000-0000-0000-000000000000\""))]
    pub followed: EntityRef,
    pub has_started: bool,
}

#[doc = "Camera that follows the target character at one fixed angle and distance (top, side or quarter view); the look input does not turn it."]
#[derive(Clone, Debug, Reflect, Component)]
#[component(root_only, requires(Camera, Transform))]
pub struct FixedAngleCamera {
    #[field(default = true)]
    pub enabled: bool,
    #[doc = "Player slot whose controlled character the camera follows while Target is unset"]
    pub follow_player_slot: u32,
    #[doc = "Uuid of an entity to follow instead of the player's character (cutscene, spectating)"]
    #[field(default = read("\"00000000-0000-0000-0000-000000000000\""))]
    pub target: EntityRef,
    #[doc = "Turn around the up axis; 0 looks along -Z, and the player walks up the screen along it"]
    pub yaw_deg: f32,
    #[doc = "Tilt as in a Transform rotation (positive looks up): -90 = top view, 0 = side view"]
    #[field(default = -55.0, range(-90.0, 90.0))]
    pub pitch_deg: f32,
    #[doc = "Distance from the pivot back along the view"]
    #[field(default = 14.0, at_least = 0.1)]
    pub distance_m: f32,
    #[doc = "Point above the target the camera looks at"]
    #[field(default = read("[0.0, 1.0, 0.0]"))]
    pub pivot_offset_m: Vec3,
    #[doc = "Vertical field of view of a perspective Projection"]
    #[field(default = 40.0, range(20.0, 130.0))]
    pub fov_deg: f32,
}

#[doc = "Volumetric fog of the scene: froxel in-scatter (sun + clustered local lights), height fog, spot beams."]
#[derive(Clone, Debug, Reflect, Component)]
#[component(root_only, requires(Environment))]
pub struct Fog {
    #[field(flatten)]
    pub fog: FogFog,
}

#[doc = "Starts the game in this scene: the first tick enters the game's initial state (its title, for example). A scene without one stays in no game state until the game asks for one."]
#[derive(Clone, Debug, Reflect, Component)]
pub struct GameStart {}

#[doc = "Showcase: grows its entity from nothing, holds it and shrinks it away"]
#[derive(Clone, Debug, Reflect, Component)]
pub struct Grow {
    pub delay_sec: f32,
    #[field(default = 0.12)]
    pub grow_sec: f32,
    #[field(default = 1.0)]
    pub hold_sec: f32,
    #[field(default = 0.4)]
    pub shrink_sec: f32,
    #[field(default = read("[1.0, 1.0, 1.0]"))]
    pub scale: Vec3,
    #[field(read_only)]
    pub age_sec: f32,
}

#[doc = "UI showcase: a hero of the character window"]
#[derive(Clone, Debug, Reflect, Component)]
pub struct Hero {
    #[doc = "Place in the list, from 0"]
    pub order: u32,
    #[doc = "Its texts are the keys hero.<Name> and hero.<Name>.title, its picture heroes/<Name>"]
    pub name: StringId,
    #[doc = "Its text is the key path.<Path>, its picture icons/<Path>"]
    pub path: StringId,
    #[doc = "Its text is the key element.<Element>, its picture icons/<Element>"]
    pub element: StringId,
    #[field(default = 5)]
    pub stars: u32,
    #[field(default = 1)]
    pub level: u32,
    #[field(default = 1)]
    pub max_level: u32,
    #[doc = "Of what the next level takes, 0 to 1"]
    pub experience: f32,
    pub stats: Vec<elements::HeroStat>,
    pub skill_points: u32,
    pub skills: Vec<elements::HeroSkill>,
    #[doc = "The Kind of the HeroGear it holds"]
    pub gear: StringId,
    pub lines: Vec<elements::HeroLine>,
}

#[doc = "UI showcase: the hero on the stage shows the mood of the voice line"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Expression))]
pub struct HeroFace {
    #[doc = "Where the hero looks before it is turned"]
    pub yaw: f32,
    #[field(default = 6.0)]
    pub follow_per_sec: f32,
    #[doc = "Relaxed weight while no line is read"]
    pub smile: f32,
}

#[doc = "UI showcase: gear that a hero can hold"]
#[derive(Clone, Debug, Reflect, Component)]
pub struct HeroGear {
    pub order: u32,
    #[doc = "Its texts are the keys hero_gear.<Kind> and hero_gear.<Kind>.note, its picture cards/<Kind>"]
    pub kind: StringId,
    #[field(default = 3)]
    pub stars: u32,
    #[doc = "The value it raises"]
    pub stat: StringId,
    #[doc = "Added to that value"]
    pub amount: f32,
    pub percent: bool,
}

#[doc = "UI showcase: the hero greets when it steps into view"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Hero))]
pub struct HeroGreeting {
    #[doc = "State of the hero's animation graph"]
    pub state_name: StringId,
    #[field(transient)]
    pub on_stage: bool,
}

#[doc = "World object offering one or more interaction affordances and optional slots"]
#[derive(Clone, Debug, Reflect, Component)]
pub struct Interactable {
    #[doc = "Affordances this target offers"]
    pub actions: Vec<elements::InteractionActionItem>,
    #[doc = "Optional exclusive slots for multi-user contention or seating"]
    pub slots: Vec<elements::InteractionSlotItem>,
    #[doc = "Farthest an interactor can stand from this target"]
    #[field(default = 2.0, at_least = 0.0)]
    pub max_distance_m: f32,
    #[doc = "Off disables discovery, active progress and slot claims"]
    #[field(default = true)]
    pub enabled: bool,
}

#[doc = "Actions already taken this tick and live slot reservations of an Interactable (runtime only)"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(runtime_of = Interactable)]
pub struct InteractableRuntime {
    pub actions_taken_this_tick: Vec<StringId>,
    pub slots: Vec<elements::InteractionSlotStateItem>,
}

#[doc = "A character or actor that discovers and uses interactables"]
#[derive(Clone, Debug, Reflect, Component)]
pub struct Interactor {
    #[doc = "How candidates are discovered each tick (Manual for NPCs using InteractRequest)"]
    #[field(default = read("\"Camera\""))]
    pub probe_mode: choices::ProbeMode,
    #[doc = "Maximum interaction distance from this interactor"]
    #[field(default = 2.5, at_least = 0.0)]
    pub reach_m: f32,
    #[doc = "Sphere radius used for Camera and BodyForward sweeps"]
    #[field(default = 0.1, at_least = 0.0)]
    pub probe_radius_m: f32,
    #[doc = "Local offset for BodyForward sweeps and line-of-sight rays"]
    #[field(default = read("[0.0, 1.0, 0.0]"))]
    pub probe_offset_m: Vec3,
    #[doc = "Hysteresis score bonus keeping the current proximity target across close boundaries"]
    #[field(default = 0.15, at_least = 0.0)]
    pub focus_stickiness_weight: f32,
    #[doc = "Optional Sensor entity gathering nearby candidates in Proximity modes"]
    #[field(default = read("\"00000000-0000-0000-0000-000000000000\""))]
    pub proximity_sensor: EntityRef,
    #[doc = "Input action that cycles among multiple options on the focused target"]
    #[field(default = read("\"interact_next\""))]
    pub cycle_input_action: StringId,
    #[doc = "Accessibility option turning Hold timed actions into Toggle while keeping DurationSec"]
    pub toggle_sustained_interactions: bool,
    #[doc = "True cancels active sustained progress when simulation pauses; false freezes it"]
    pub cancel_on_pause: bool,
}

#[doc = "Per-tick game overrides for the interactor's candidate target"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Interactor))]
pub struct InteractorOverrides {
    #[field(default = read("\"00000000-0000-0000-0000-000000000000\""), transient)]
    pub target: EntityRef,
    #[field(transient)]
    pub overrides: Vec<elements::InteractionOverrideItem>,
}

#[doc = "Candidate, evaluated options, selection and sustained progress of an Interactor (runtime only)"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(runtime_of = Interactor)]
pub struct InteractorRuntime {
    #[field(default = read("\"00000000-0000-0000-0000-000000000000\""), replicated(owner))]
    pub candidate: EntityRef,
    #[field(default = read("\"00000000-0000-0000-0000-000000000000\""))]
    pub focused: EntityRef,
    pub options: Vec<elements::InteractionOptionItem>,
    pub selected_index: u32,
    pub selected_action: StringId,
    pub selected_slot: StringId,
    #[field(default = read("\"Hidden\""))]
    pub selected_availability: choices::Availability,
    pub prompt: String,
    pub disabled_reason: String,
    pub in_progress: bool,
    pub elapsed_sec: f32,
    pub duration_sec: f32,
    pub progress_fraction: f32,
    #[field(default = read("\"00000000-0000-0000-0000-000000000000\""))]
    pub active_player: EntityRef,
    pub active_input_action: StringId,
    pub active_toggle_mode: bool,
    #[field(replicated(owner))]
    pub completed_count: u32,
    #[field(default = read("\"00000000-0000-0000-0000-000000000000\""), replicated(owner))]
    pub completed_target: EntityRef,
    #[field(replicated(owner))]
    pub completed_action: StringId,
    #[field(replicated(owner))]
    pub completed_slot: StringId,
    pub announced_count: Option<u32>,
}

#[doc = "Moves the entity between poses when the game sends a MoverMoveRequest (doors, lifts, platforms)"]
#[derive(Clone, Debug, Reflect, Component)]
pub struct KinematicMover {
    #[doc = "How long one move takes, whatever its length"]
    #[field(default = 1.0, at_least = 0.0)]
    pub move_duration_sec: f32,
}

#[doc = "Where a kinematic mover rests and the move under way (runtime only)"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(runtime_of = KinematicMover, saved_in_game)]
pub struct KinematicMoverRuntime {
    pub rest_position: WorldPosition,
    pub rest_rotation: Quat,
    pub left_position: WorldPosition,
    pub left_rotation: Quat,
    pub from_position: WorldPosition,
    pub from_rotation: Quat,
    pub to_position: WorldPosition,
    pub to_rotation: Quat,
    pub move_progress_fraction: f32,
    pub moving: bool,
    pub has_rest: bool,
}

#[doc = "Showcase: buttons that switch between the scenes of one level"]
#[derive(Clone, Debug, Reflect, Component)]
pub struct LevelVariants {
    pub screen: UiScreenPath,
    pub variants: Vec<elements::LevelVariant>,
}

#[doc = "Showcase: brings its point light up and down once"]
#[derive(Clone, Debug, Reflect, Component)]
pub struct LightPulse {
    #[field(default = 1000.0)]
    pub peak_lm: f32,
    pub delay_sec: f32,
    #[field(default = 0.05)]
    pub rise_sec: f32,
    pub hold_sec: f32,
    #[field(default = 0.5)]
    pub fall_sec: f32,
    #[field(read_only)]
    pub age_sec: f32,
}

#[doc = "One person playing: their input slot and the entity they steer now (outlives that entity). The engine makes it when the player joins (runtime only)."]
#[derive(Clone, Debug, Reflect, Component)]
#[component(runtime_only, root_only)]
pub struct Player {
    #[doc = "Who plays; the same on every machine, in every save and after joining again"]
    pub person: String,
    #[doc = "Input slot: 0 = this machine's keyboard, mouse and gamepad; others play with a gamepad of their own (LocalPlayersRequest) or through Runtime::SubmitPlayerInput; unset = plays on another machine"]
    #[field(at_most = 3.0)]
    pub slot: Option<u32>,
    #[doc = "False while the person's machine is not in the game; what they steered waits for them"]
    pub connected: bool,
    #[doc = "Uuid of the entity this player steers now; unset = none"]
    #[field(replicated())]
    pub controlled: EntityRef,
    #[doc = "input_bindings context this player's input is read in from the next tick on, e.g. on foot or driving"]
    #[field(replicated(owner))]
    pub input_context: StringId,
}

#[doc = "What the engine tracks about a player (runtime only)"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(runtime_of = Player)]
pub struct PlayerRuntime {
    #[doc = "True from the join until the game's player-joined systems ran for this player"]
    pub joining: bool,
}

#[doc = "A place a joining player's character may start: this entity's position and facing (-Z)."]
#[derive(Clone, Debug, Reflect, Component)]
#[component(root_only, requires(Transform))]
pub struct PlayerStart {}

#[doc = "Cinematic post-processing of the camera (auto-exposure range, Bokeh DoF, motion blur, Mip-chain Dual-Kawase bloom, color grading + 3D LUT, screen-space AO, vignette, film grain)."]
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Camera))]
pub struct PostProcess {
    #[field(range(-8.0, 8.0))]
    pub exposure_compensation_ev: f32,
    #[doc = "Lowest auto-exposure adjustment in stops relative to the camera's EV100 (darkest)"]
    #[field(default = -2.737, advanced, range(-16.0, 0.0))]
    pub auto_exposure_min_compensation_ev: f32,
    #[doc = "Highest auto-exposure adjustment in stops relative to the camera's EV100, local exposure of dark areas included (brightest; near 0 keeps dark rooms dark)"]
    #[field(default = 2.0, advanced, range(0.0, 16.0))]
    pub auto_exposure_max_compensation_ev: f32,
    #[field(default = 14.0, advanced, range(1.0, 32.0))]
    pub dof_max_coc_radius_pixels: f32,
    #[field(flatten)]
    pub motion_blur: PostProcessMotionBlur,
    #[field(flatten)]
    pub bloom: PostProcessBloom,
    #[field(flatten)]
    pub color_grading: PostProcessColorGrading,
    pub lut_path: ColorLutPath,
    #[field(flatten)]
    pub ao: PostProcessAo,
    #[field(flatten)]
    pub screen_effects: PostProcessScreenEffects,
}

#[doc = "Box that changes the camera's PostProcess values while the camera is in or near it. Only the values set here change; the rest stay the camera's. Volumes blend in order of Priority"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Transform))]
pub struct PostProcessVolume {
    #[doc = "Cover the whole scene instead of the box"]
    pub infinite_extent: bool,
    #[doc = "Half size of the box in meters, before the entity's rotation and scale"]
    #[field(default = read("[5.0, 3.0, 5.0]"), at_least = 0.0, step = 0.1)]
    pub half_extents_m: Vec3,
    #[doc = "Distance outside the box over which the volume fades out (0 = a hard border)"]
    #[field(default = 1.0, at_least = 0.0, step = 0.05)]
    pub outer_blend_distance_m: f32,
    #[doc = "Where volumes overlap, the higher priority blends last and wins"]
    pub priority: i32,
    #[doc = "How far the values move from the camera's to the volume's inside the box (0 = off, 1 = fully)"]
    #[field(default = 1.0, range(0.0, 1.0))]
    pub blend_weight: f32,
    #[field(range(-8.0, 8.0))]
    pub exposure_compensation_ev: Option<f32>,
    #[doc = "Lowest auto-exposure adjustment in stops relative to the camera's EV100 (darkest)"]
    #[field(when_set = -2.737, advanced, range(-16.0, 0.0))]
    pub auto_exposure_min_compensation_ev: Option<f32>,
    #[doc = "Highest auto-exposure adjustment in stops relative to the camera's EV100, local exposure of dark areas included (brightest; near 0 keeps dark rooms dark)"]
    #[field(when_set = 2.0, advanced, range(0.0, 16.0))]
    pub auto_exposure_max_compensation_ev: Option<f32>,
    #[field(flatten)]
    pub motion_blur: PostProcessVolumeMotionBlur,
    #[field(flatten)]
    pub bloom: PostProcessVolumeBloom,
    #[field(flatten)]
    pub color_grading: PostProcessVolumeColorGrading,
    #[field(flatten)]
    pub ao: PostProcessVolumeAo,
    #[field(flatten)]
    pub screen_effects: PostProcessVolumeScreenEffects,
}

#[doc = "UI showcase: the results of a round and how they come in"]
#[derive(Clone, Debug, Reflect, Component)]
pub struct Report {
    pub lines: Vec<elements::ReportLine>,
    pub score: u32,
    #[doc = "Its text is the key grade.<Grade>"]
    pub grade: StringId,
    #[doc = "When the first line comes in"]
    pub first_line_sec: f32,
    #[doc = "Between two lines"]
    #[field(default = 0.3)]
    pub line_sec: f32,
    #[doc = "How long a number counts up"]
    #[field(default = 0.6)]
    pub count_sec: f32,
}

#[doc = "UI showcase: what all heroes of the character window share"]
#[derive(Clone, Debug, Reflect, Component)]
pub struct Roster {
    #[doc = "stats, gear, skills or record, in the order of the buttons"]
    pub tabs: Vec<StringId>,
    #[doc = "For levels"]
    pub materials: u32,
    #[field(default = 1)]
    pub materials_per_press: u32,
    #[doc = "Of a level"]
    #[field(default = 0.1)]
    pub experience_per_material: f32,
    #[doc = "How fast the bar follows the experience"]
    #[field(default = 1.5)]
    pub fill_per_sec: f32,
}

#[doc = "UI showcase: films the hero that the character window shows"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Camera))]
pub struct RosterCamera {
    pub views: Vec<elements::RosterView>,
    #[field(default = 4.0)]
    pub follow_per_sec: f32,
    #[doc = "How much further away the camera starts at a new hero"]
    #[field(default = 1.15)]
    pub arrive_scale: f32,
    #[field(transient)]
    pub hero_changes: u32,
    #[field(transient)]
    pub placed: bool,
    #[field(transient)]
    pub eye: Vec3,
    #[field(transient)]
    pub look_at: Vec3,
}

#[doc = "Save files keep this entity and its children"]
#[derive(Clone, Debug, Reflect, Component)]
pub struct Saved {}

#[doc = "UI showcase: a thing the scanner names"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Transform))]
pub struct ScanTarget {
    #[doc = "Its text is the key item.<Kind>"]
    pub kind: StringId,
    #[doc = "Of its middle over its origin"]
    pub height_m: f32,
    #[doc = "How large the frame around it is"]
    #[field(default = 0.1)]
    pub size_m: f32,
}

#[doc = "UI showcase: a camera that looks around for the scanner"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Camera))]
pub struct ScanView {
    pub middle_yaw: f32,
    #[doc = "How far it turns to each side"]
    #[field(default = 30.0)]
    pub reach: f32,
    #[field(default = 30.0)]
    pub turn_deg_per_sec: f32,
    pub yaw: f32,
    pub pitch: f32,
    #[doc = "How near the middle a thing must be to be locked"]
    #[field(default = 6.0)]
    pub lock_deg: f32,
    #[field(default = 1.0)]
    pub lock_sec: f32,
    #[doc = "Of a full shield"]
    #[field(default = 0.1)]
    pub hit_damage: f32,
    #[field(default = 0.05)]
    pub repair_per_sec: f32,
    #[field(default = 0.3)]
    pub low_shield: f32,
}

#[doc = "UI showcase: how the split-flap board turns"]
#[derive(Clone, Debug, Reflect, Component)]
pub struct ScheduleBoard {
    #[field(default = 1)]
    pub rows: u32,
    #[doc = "One flap"]
    #[field(default = 0.1)]
    pub flap_sec: f32,
    #[doc = "How much later each row starts"]
    pub row_delay_sec: f32,
    #[doc = "Until the first event leaves and the others move up"]
    #[field(default = 10.0)]
    pub stay_sec: f32,
    #[doc = "In the order their flaps hang"]
    pub events: Vec<StringId>,
    pub remarks: Vec<StringId>,
}

#[doc = "UI showcase: an event on the board"]
#[derive(Clone, Debug, Reflect, Component)]
pub struct ScheduledEvent {
    pub order: u32,
    #[doc = "Four digits"]
    pub time: String,
    #[doc = "Its text is the key event.<Event>"]
    pub event: StringId,
    pub channel: u32,
    #[doc = "Its text is the key remark.<Remark>"]
    pub remark: StringId,
}

#[doc = "UI showcase: what the settings form starts with"]
#[derive(Clone, Debug, Reflect, Component)]
pub struct SettingsForm {
    pub music: f32,
    pub effects: f32,
    pub subtitles: bool,
    pub invert_look: bool,
    pub player_name: StringId,
}

#[doc = "Draws the sky from the air of an Earth-like planet and the direction of the sun, which also colors the sunlight. IlluminanceLux of the sun is then its light above the air (about 128000), and of the Environment only GroundColor is used."]
#[derive(Clone, Debug, Reflect, Component)]
#[component(root_only, requires(Environment))]
pub struct SkyAtmosphere {
    #[doc = "How much dust and moisture the air holds: 1 = a clear day, 5 = hazy"]
    #[field(default = 1.0, range(0.0, 50.0), slider(0.0, 10.0))]
    pub haze_scale: f32,
    #[doc = "Height of the world's y = 0 above the sea"]
    #[field(range(0.0, 20000.0), slider(0.0, 4000.0))]
    pub ground_height_m: f32,
}

#[doc = "Gives the sky of SkyAtmosphere a painted look: its colors are multiplied by these factors, and 1 leaves them as in nature. HighSun holds from 30 degrees above the horizon, LowSun at 3 degrees and SetSun from 6 degrees below it; between them the factors blend. The light on the ground and on the clouds follows."]
#[derive(Clone, Debug, Reflect, Component)]
#[component(root_only, requires(SkyAtmosphere))]
pub struct SkyColors {
    #[field(flatten)]
    pub high_sun: SkyColorsHighSun,
    #[field(flatten)]
    pub low_sun: SkyColorsLowSun,
    #[field(flatten)]
    pub set_sun: SkyColorsSetSun,
}

#[doc = "Showcase: spawns a prefab at its place once, after a delay"]
#[derive(Clone, Debug, Reflect, Component)]
pub struct SpawnAfter {
    pub prefab: PrefabPath,
    pub delay_sec: f32,
    #[field(read_only)]
    pub age_sec: f32,
    #[field(read_only)]
    pub spawned: bool,
}

#[doc = "Showcase: a flying spell that spawns its impact where it arrives"]
#[derive(Clone, Debug, Reflect, Component)]
pub struct SpellBolt {
    pub impact: PrefabPath,
    pub from: WorldPosition,
    pub to: WorldPosition,
    #[field(default = 1.0)]
    pub duration_sec: f32,
    pub arc_m: f32,
    pub age_sec: f32,
}

#[doc = "Showcase: casts a spell at its target once: cast, bolt, impact"]
#[derive(Clone, Debug, Reflect, Component)]
pub struct SpellCaster {
    pub cast: PrefabPath,
    pub bolt: PrefabPath,
    pub impact: PrefabPath,
    #[field(default = read("\"00000000-0000-0000-0000-000000000000\""))]
    pub target: EntityRef,
    #[doc = "Character whose hands follow the cast through its HandIk"]
    #[field(default = read("\"00000000-0000-0000-0000-000000000000\""))]
    pub body: EntityRef,
    pub first_cast_sec: f32,
    #[doc = "From the start of the cast until the bolt leaves"]
    #[field(default = 1.0)]
    pub release_sec: f32,
    #[field(default = 30.0)]
    pub bolt_speed_mps: f32,
    pub bolt_arc_m: f32,
    #[doc = "Where the right hand is held, in the body's model space"]
    pub right_hand_m: Vec3,
    pub left_hand_m: Vec3,
    #[field(default = 0.5)]
    pub hand_raise_sec: f32,
    #[doc = "How far the hands draw back until the release"]
    pub hand_draw_m: f32,
    #[doc = "How far the hands push forward at the release"]
    pub hand_push_m: f32,
    #[field(default = 0.1)]
    pub hand_push_sec: f32,
    #[field(default = 0.5)]
    pub hand_lower_delay_sec: f32,
    #[field(default = 0.7)]
    pub hand_lower_sec: f32,
    #[field(read_only)]
    pub time_sec: f32,
    #[field(read_only)]
    pub cast_spawned: bool,
    #[field(read_only)]
    pub bolt_spawned: bool,
}

#[doc = "UI showcase: the chest"]
#[derive(Clone, Debug, Reflect, Component)]
pub struct Storage {
    #[field(default = 1)]
    pub drawers: u32,
    pub selected: u32,
}

#[doc = "UI showcase: a thing in a drawer"]
#[derive(Clone, Debug, Reflect, Component)]
pub struct StoredItem {
    #[doc = "From 0, along the rows"]
    pub drawer: u32,
    #[doc = "Its texts are the keys item.<Kind> and item.<Kind>.note"]
    pub kind: StringId,
    #[field(default = 1)]
    pub count: u32,
}

#[doc = "Showcase: swings its entity a little, like cloth in the wind"]
#[derive(Clone, Debug, Reflect, Component)]
pub struct Sway {
    #[field(default = 3.0)]
    pub pitch_deg: f32,
    #[field(default = 0.3)]
    pub speed_hz: f32,
    #[field(default = 0.06)]
    pub stretch_ratio: f32,
    #[field(read_only)]
    pub age_sec: f32,
}

#[doc = "3rd-person spring-arm orbit camera controller with wall avoidance."]
#[derive(Clone, Debug, Reflect, Component)]
#[component(root_only, requires(Camera, Transform))]
pub struct ThirdPersonCamera {
    #[field(default = true)]
    pub enabled: bool,
    #[doc = "Player slot whose controlled character the camera follows while Target is unset"]
    pub follow_player_slot: u32,
    #[doc = "Uuid of an entity to follow instead of the player's character (cutscene, spectating)"]
    #[field(default = read("\"00000000-0000-0000-0000-000000000000\""))]
    pub target: EntityRef,
    #[doc = "Entity game logic points the camera at instead of the target (e.g. a moving platform the player rides); unset = the target"]
    #[field(default = read("\"00000000-0000-0000-0000-000000000000\""), read_only)]
    pub pivot_override: EntityRef,
    pub start_yaw_deg: f32,
    #[field(default = -16.0)]
    pub start_pitch_deg: f32,
    #[field(default = 3.6, at_least = 0.2)]
    pub arm_length_m: f32,
    #[field(default = read("[0.0, 1.52, 0.0]"))]
    pub pivot_offset_m: Vec3,
    #[field(default = read("[0.36, 0.06, 0.0]"))]
    pub shoulder_offset_m: Vec3,
    #[field(default = 0.22, at_least = 0.02)]
    pub probe_sphere_radius_m: f32,
    #[field(default = 7.5, at_least = 0.0)]
    pub collision_recover_rate_per_sec: f32,
    #[field(default = -70.0, range(-90.0, 0.0))]
    pub pitch_min_deg: f32,
    #[field(default = 52.0, range(0.0, 90.0))]
    pub pitch_max_deg: f32,
    #[field(default = 0.22, at_least = 0.0)]
    pub look_sensitivity_deg_per_unit: f32,
    #[field(default = 58.0, range(20.0, 130.0))]
    pub fov_deg: f32,
}

#[doc = "Look direction and spring-arm length the camera rig computed (runtime only)"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(runtime_of = ThirdPersonCamera)]
pub struct ThirdPersonCameraRuntime {
    pub orbit_yaw_deg: f32,
    #[field(default = -16.0)]
    pub orbit_pitch_deg: f32,
    #[field(default = 3.6)]
    pub current_arm_length_m: f32,
    #[field(default = 1.0)]
    pub shoulder_fraction: f32,
    pub wall_occluded: bool,
    #[field(default = read("\"00000000-0000-0000-0000-000000000000\""))]
    pub followed: EntityRef,
    pub has_started: bool,
}

#[doc = "How toon characters of the scene look, one group per part of them."]
#[derive(Clone, Debug, Reflect, Component)]
#[component(root_only, requires(Environment))]
pub struct Toon {
    #[field(flatten)]
    pub skin: ToonSkin,
    #[field(flatten)]
    pub hair: ToonHair,
    #[field(flatten)]
    pub cloth: ToonCloth,
    #[field(flatten)]
    pub metal: ToonMetal,
    #[field(flatten)]
    pub other: ToonOther,
    #[field(flatten)]
    pub outline: ToonOutline,
    #[field(flatten)]
    pub rim: ToonRim,
    #[field(flatten)]
    pub light: ToonLight,
    #[field(flatten)]
    pub hair_shine: ToonHairShine,
    #[field(flatten)]
    pub shine: ToonShine,
    #[field(flatten)]
    pub eyes: ToonEyes,
    #[field(flatten)]
    pub eyes_through_hair: ToonEyesThroughHair,
    #[field(flatten)]
    pub bangs_shadow: ToonBangsShadow,
    #[field(flatten)]
    pub face: ToonFace,
    #[field(flatten)]
    pub skin_glow: ToonSkinGlow,
}

#[doc = "Toon showcase: films the character and lights it as chosen"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Camera))]
pub struct ToonStage {
    pub screen: UiScreenPath,
    pub lights: Vec<elements::ToonLight>,
    pub views: Vec<elements::ToonView>,
    pub moods: Vec<elements::ToonMood>,
    pub poses: Vec<elements::ToonPose>,
    #[doc = "Spawned with the mesh, skeleton and avatar of the chosen model"]
    pub character: PrefabPath,
    #[doc = "Eye height of the character the views are made for; they scale to a taller or smaller one"]
    #[field(default = 1.4)]
    pub views_eye_height_m: f32,
    #[field(default = 4.0)]
    pub follow_per_sec: f32,
    #[field(transient)]
    pub placed: bool,
    #[field(default = read("\"00000000-0000-0000-0000-000000000000\""), transient)]
    pub filmed: EntityRef,
    #[field(default = 1.0, transient)]
    pub view_scale: f32,
    #[field(transient)]
    pub eye: Vec3,
    #[field(transient)]
    pub look_at: Vec3,
    #[field(default = 30.0, transient)]
    pub fov_y: f32,
}

#[doc = "UI showcase: opens a screen and films it from this camera"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Camera))]
pub struct UiPage {
    #[doc = "Place in the level, from 0"]
    pub order: u32,
    #[doc = "The look the page is an example of: its text is the key style.<Style>"]
    pub style: StringId,
    #[doc = "Its text is the key page.<Title>"]
    pub title: StringId,
    pub screen: UiScreenPath,
}

#[doc = "Showcase: films a level from one of its views and opens the screen"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Camera))]
pub struct ViewCamera {
    pub screen: UiScreenPath,
    pub views: Vec<elements::CameraView>,
    #[field(default = 3.0)]
    pub follow_per_sec: f32,
    #[field(transient)]
    pub placed: bool,
    #[field(transient)]
    pub eye: Vec3,
    #[field(transient)]
    pub look_at: Vec3,
    #[field(default = 35.0, transient)]
    pub fov_y: f32,
}

#[doc = "Weather showcase: the weather prefabs that the screen offers"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Weather))]
pub struct WeatherPicker {
    pub weathers: Vec<String>,
    #[doc = "Which of Weathers the scene's Weather came from, counted from 0"]
    pub current: u32,
}

#[doc = "UI showcase: a thing on the bench and the parts it can get"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Transform))]
pub struct Workbench {
    pub scrap: u32,
    #[doc = "How long the key is held"]
    #[field(default = 1.0)]
    pub build_sec: f32,
    pub stats: Vec<elements::BenchStat>,
    pub parts: Vec<elements::BenchPart>,
}

#[doc = "What a first-person camera shows of the weapon its character has equipped; looks only, spawned under the camera from the weapon's FirstPersonModel prefab."]
#[derive(Clone, Debug, Reflect, Component)]
pub struct FirstPersonModel {
    #[field(default = read("\"00000000-0000-0000-0000-000000000000\""))]
    pub weapon: EntityRef,
    #[field(default = read("\"00000000-0000-0000-0000-000000000000\""))]
    pub muzzle_flash: EntityRef,
}

#[doc = "First-person sample ball fired by a ProjectileLauncher; removed when its lifetime runs out."]
#[derive(Clone, Debug, Reflect, Component)]
pub struct Projectile {
    #[field(default = read("\"00000000-0000-0000-0000-000000000000\""), replicated())]
    pub launcher: EntityRef,
    pub remaining_lifetime_sec: f32,
    pub shot_number: u32,
    #[field(default = read("\"00000000-0000-0000-0000-000000000000\""), read_only, replicated())]
    pub first_hit: EntityRef,
    #[field(read_only, replicated())]
    pub hit_position: WorldPosition,
    #[doc = "Away from what it hit"]
    #[field(read_only, replicated())]
    pub hit_normal: Vec3,
    #[doc = "This machine has shown the impact effect"]
    #[field(read_only)]
    pub showed_impact: bool,
}

#[doc = "First-person sample weapon: while a player's character has it equipped (WeaponHolder), primary_action fires physical balls along that character's first-person view."]
#[derive(Clone, Debug, Reflect, Component)]
pub struct ProjectileLauncher {
    #[field(default = true)]
    pub enabled: bool,
    #[field(default = 32.0)]
    pub launch_speed_mps: f32,
    #[field(default = 0.11, at_least = 0.01)]
    pub projectile_radius_m: f32,
    #[field(default = 3.0, at_least = 0.01)]
    pub projectile_mass_kg: f32,
    #[field(default = 6.0, at_least = 0.01)]
    pub projectile_lifetime_sec: f32,
    #[field(default = 0.15)]
    pub fire_interval_sec: f32,
    #[field(default = 0.7)]
    pub muzzle_distance_m: f32,
    #[field(default = 24)]
    pub max_live_projectiles: u32,
    pub first_person_model: PrefabPath,
    pub impact_effect: PrefabPath,
    #[field(read_only)]
    pub cooldown_remaining_sec: f32,
    #[field(read_only, replicated(owner))]
    pub shots_fired: u32,
    #[doc = "Eye position at the last shot"]
    #[field(read_only, replicated(owner))]
    pub aim_position: WorldPosition,
    #[doc = "Direction of the last shot"]
    #[field(read_only, replicated(owner))]
    pub aim_direction: Vec3,
    #[doc = "Shots that a ball was made for; it catches up with ShotsFired"]
    #[field(read_only)]
    pub shots_launched: u32,
}

#[doc = "First-person sample character that carries weapons as its ChildOf children and fires the equipped one."]
#[derive(Clone, Debug, Reflect, Component)]
pub struct WeaponHolder {
    #[field(default = read("\"00000000-0000-0000-0000-000000000000\""))]
    pub equipped: EntityRef,
}

#[doc = "Horror sample chaser: patrols, chases what it sees and searches where it lost it or heard something (game://behaviors/chaser.behavior.json); catches within CatchDistanceM."]
#[derive(Clone, Debug, Reflect, Component)]
pub struct Chaser {
    #[field(default = 1.2, at_least = 0.0)]
    pub patrol_speed_mps: f32,
    #[field(default = 1.9, at_least = 0.0)]
    pub chase_speed_mps: f32,
    #[field(default = 1.2, at_least = 0.0)]
    pub catch_distance_m: f32,
    #[field(default = 2.0, at_least = 0.0)]
    pub search_spot_distance_m: f32,
    #[doc = "Chasing: how far the target may move from the walk's destination before a new walk starts."]
    #[field(default = 0.5, at_least = 0.0)]
    pub chase_retarget_m: f64,
    #[doc = "Patrolling or searching: how far the destination may move before a new walk starts, and how close to a place an ended walk's destination must be to count as a walk there."]
    #[field(default = 0.05, at_least = 0.0)]
    pub retarget_m: f64,
    #[doc = "How far ahead along its path the chaser finds a closed door to open."]
    #[field(default = 1.0, at_least = 0.0)]
    pub door_reach_m: f64,
    #[doc = "Height above the body's origin of the ray that looks for a door."]
    #[field(default = 1.0)]
    pub door_handle_height_m: f64,
    #[field(default = read("{\"DurationSec\": 2.0, \"ElapsedSec\": 0.0, \"Repeating\": false}"))]
    pub restart_timer: GameTimer,
    #[field(default = read("\"00000000-0000-0000-0000-000000000000\""), read_only)]
    pub patrol_stop: EntityRef,
    #[field(read_only)]
    pub last_known_position: WorldPosition,
    #[field(read_only)]
    pub search_spot: u32,
    #[field(read_only)]
    pub waits_for_reveal: bool,
}

#[doc = "Horror sample marker: a stop of the chaser's patrol and the stop after it."]
#[derive(Clone, Debug, Reflect, Component)]
pub struct ChaserPatrolPoint {
    #[field(default = read("\"00000000-0000-0000-0000-000000000000\""))]
    pub next: EntityRef,
}

#[doc = "Horror sample marker where the chaser appears."]
#[derive(Clone, Debug, Reflect, Component)]
pub struct ChaserStart {}

#[doc = "Horror sample hinged door (a KinematicMover with its origin on the hinge): open and close affordances swing it; with a RequiredKey it stays shut until the user carries that key."]
#[derive(Clone, Debug, Reflect, Component)]
pub struct Door {
    pub required_key: StringId,
    #[field(default = 100.0)]
    pub open_angle_deg: f32,
    pub open_sound: SoundCuePath,
    pub close_sound: SoundCuePath,
    pub locked_sound: SoundCuePath,
    #[field(default = 4.5, at_least = 0.0)]
    pub noise_range_m: f32,
    #[field(read_only)]
    pub unlocked: bool,
    #[field(read_only)]
    pub open: bool,
}

#[doc = "Horror sample drawer (a KinematicMover with its origin in the middle of its top face): open and close affordances slide it; its Contents appear the first time it opens."]
#[derive(Clone, Debug, Reflect, Component)]
pub struct Drawer {
    #[field(default = 0.4, at_least = 0.0)]
    pub open_distance_m: f32,
    pub contents: PrefabPath,
    pub slide_sound: SoundCuePath,
    #[field(read_only)]
    pub open: bool,
    #[field(read_only)]
    pub opened_before: bool,
}

#[doc = "Horror sample escape area: a player character that comes into this entity's sensor escapes."]
#[derive(Clone, Debug, Reflect, Component)]
pub struct ExitZone {}

#[doc = "Horror sample: a wardrobe's inside (a sensor). A chaser that saw a player in it opens its Door when near."]
#[derive(Clone, Debug, Reflect, Component)]
pub struct HidingSpot {
    #[field(default = read("\"00000000-0000-0000-0000-000000000000\""))]
    pub door: EntityRef,
    #[field(default = 2.2, at_least = 0.0)]
    pub open_reach_m: f32,
    #[field(default = 1.8, at_least = 0.0)]
    pub front_m: f32,
    #[field(default = read("\"00000000-0000-0000-0000-000000000000\""), read_only)]
    pub seen_inside_by: EntityRef,
}

#[doc = "Horror sample item that gives its key to the character that completes its take affordance, then disappears."]
#[derive(Clone, Debug, Reflect, Component)]
pub struct KeyPickup {
    pub key: StringId,
    pub pick_up_sound: SoundCuePath,
}

#[doc = "Horror sample keys a character carries, in pickup order; locked doors read it."]
#[derive(Clone, Debug, Reflect, Component)]
pub struct KeyRing {
    pub keys: Vec<StringId>,
}

#[doc = "Horror sample note that the character using its read affordance reads."]
#[derive(Clone, Debug, Reflect, Component)]
pub struct Memo {
    pub memo: StringId,
    pub read_sound: SoundCuePath,
}

#[doc = "Horror sample memos a character has read, in reading order."]
#[derive(Clone, Debug, Reflect, Component)]
pub struct MemoLog {
    pub read: Vec<StringId>,
}

#[doc = "Horror sample: the character is heard (ai::NoiseRequest) while it moves at MinSpeedMps or faster."]
#[derive(Clone, Debug, Reflect, Component)]
pub struct RunningNoise {
    #[field(default = 3.0, at_least = 0.0)]
    pub min_speed_mps: f32,
    #[field(default = 10.5, at_least = 0.0)]
    pub range_m: f32,
}

#[doc = "Third-person sample: a player's character below MinHeightM (off the level) starts again at a PlayerStart."]
#[derive(Clone, Debug, Reflect, Component)]
pub struct FallRespawn {
    #[field(default = -20.0)]
    pub min_height_m: f64,
}

#[doc = "Third-person sample: a player whose fallen character was despawned gets a new one at a PlayerStart."]
#[derive(Clone, Debug, Reflect, Component)]
pub struct FallRespawnPending {}

pub fn register(world: &mut World, module: &str) {
    match module {
        "showcase" => {
            world.register_component::<PostProcess>();
            world.register_component::<PostProcessVolume>();
            world.register_component::<Fog>();
            world.register_component::<SkyAtmosphere>();
            world.register_component::<SkyColors>();
            world.register_component::<Toon>();
            world.register_component::<ClothRuntime>();
            world.register_component::<ThirdPersonCamera>();
            world.register_component::<ThirdPersonCameraRuntime>();
            world.register_component::<FirstPersonCamera>();
            world.register_component::<FirstPersonCameraRuntime>();
            world.register_component::<FixedAngleCamera>();
            world.register_component::<CameraShake>();
            world.register_component::<CameraShakeRuntime>();
            world.register_component::<Player>();
            world.register_component::<PlayerRuntime>();
            world.register_component::<PlayerStart>();
            world.register_component::<GameStart>();
            world.register_component::<DespawnOnExit>();
            world.register_component::<Saved>();
            world.register_component::<Interactable>();
            world.register_component::<InteractableRuntime>();
            world.register_component::<Interactor>();
            world.register_component::<InteractorOverrides>();
            world.register_component::<InteractorRuntime>();
            world.register_component::<KinematicMover>();
            world.register_component::<KinematicMoverRuntime>();
            world.register_component::<ViewCamera>();
            world.register_component::<AgedUnit>();
            world.register_component::<ToonStage>();
            world.register_component::<LevelVariants>();
            world.register_component::<SpellCaster>();
            world.register_component::<SpellBolt>();
            world.register_component::<LightPulse>();
            world.register_component::<Grow>();
            world.register_component::<Sway>();
            world.register_component::<Expire>();
            world.register_component::<SpawnAfter>();
            world.register_component::<BreakAway>();
            world.register_component::<CameraShot>();
            world.register_component::<FilmLoop>();
            world.register_component::<BagItem>();
            world.register_component::<Bag>();
            world.register_component::<ScheduledEvent>();
            world.register_component::<ScheduleBoard>();
            world.register_component::<Report>();
            world.register_component::<Roster>();
            world.register_component::<Hero>();
            world.register_component::<HeroGear>();
            world.register_component::<RosterCamera>();
            world.register_component::<HeroFace>();
            world.register_component::<HeroGreeting>();
            world.register_component::<ScanTarget>();
            world.register_component::<ScanView>();
            world.register_component::<SettingsForm>();
            world.register_component::<UiPage>();
            world.register_component::<StoredItem>();
            world.register_component::<Storage>();
            world.register_component::<Workbench>();
            world.register_component::<BenchLight>();
            world.register_component::<BenchCamera>();
            world.register_component::<WeatherPicker>();
        }
        "first_person_sample" => {
            world.register_component::<PostProcess>();
            world.register_component::<PostProcessVolume>();
            world.register_component::<Fog>();
            world.register_component::<SkyAtmosphere>();
            world.register_component::<SkyColors>();
            world.register_component::<Toon>();
            world.register_component::<ClothRuntime>();
            world.register_component::<ThirdPersonCamera>();
            world.register_component::<ThirdPersonCameraRuntime>();
            world.register_component::<FirstPersonCamera>();
            world.register_component::<FirstPersonCameraRuntime>();
            world.register_component::<FixedAngleCamera>();
            world.register_component::<CameraShake>();
            world.register_component::<CameraShakeRuntime>();
            world.register_component::<Player>();
            world.register_component::<PlayerRuntime>();
            world.register_component::<PlayerStart>();
            world.register_component::<GameStart>();
            world.register_component::<DespawnOnExit>();
            world.register_component::<Saved>();
            world.register_component::<Interactable>();
            world.register_component::<InteractableRuntime>();
            world.register_component::<Interactor>();
            world.register_component::<InteractorOverrides>();
            world.register_component::<InteractorRuntime>();
            world.register_component::<KinematicMover>();
            world.register_component::<KinematicMoverRuntime>();
            world.register_component::<WeaponHolder>();
            world.register_component::<ProjectileLauncher>();
            world.register_component::<FirstPersonModel>();
            world.register_component::<Projectile>();
        }
        "horror_sample" => {
            world.register_component::<PostProcess>();
            world.register_component::<PostProcessVolume>();
            world.register_component::<Fog>();
            world.register_component::<SkyAtmosphere>();
            world.register_component::<SkyColors>();
            world.register_component::<Toon>();
            world.register_component::<ClothRuntime>();
            world.register_component::<ThirdPersonCamera>();
            world.register_component::<ThirdPersonCameraRuntime>();
            world.register_component::<FirstPersonCamera>();
            world.register_component::<FirstPersonCameraRuntime>();
            world.register_component::<FixedAngleCamera>();
            world.register_component::<CameraShake>();
            world.register_component::<CameraShakeRuntime>();
            world.register_component::<Player>();
            world.register_component::<PlayerRuntime>();
            world.register_component::<PlayerStart>();
            world.register_component::<GameStart>();
            world.register_component::<DespawnOnExit>();
            world.register_component::<Saved>();
            world.register_component::<Interactable>();
            world.register_component::<InteractableRuntime>();
            world.register_component::<Interactor>();
            world.register_component::<InteractorOverrides>();
            world.register_component::<InteractorRuntime>();
            world.register_component::<KinematicMover>();
            world.register_component::<KinematicMoverRuntime>();
            world.register_component::<ExitZone>();
            world.register_component::<KeyPickup>();
            world.register_component::<KeyRing>();
            world.register_component::<Door>();
            world.register_component::<Drawer>();
            world.register_component::<Memo>();
            world.register_component::<MemoLog>();
            world.register_component::<ChaserStart>();
            world.register_component::<ChaserPatrolPoint>();
            world.register_component::<Chaser>();
            world.register_component::<RunningNoise>();
            world.register_component::<HidingSpot>();
        }
        "third_person_sample" => {
            world.register_component::<PostProcess>();
            world.register_component::<PostProcessVolume>();
            world.register_component::<Fog>();
            world.register_component::<SkyAtmosphere>();
            world.register_component::<SkyColors>();
            world.register_component::<Toon>();
            world.register_component::<ClothRuntime>();
            world.register_component::<ThirdPersonCamera>();
            world.register_component::<ThirdPersonCameraRuntime>();
            world.register_component::<FirstPersonCamera>();
            world.register_component::<FirstPersonCameraRuntime>();
            world.register_component::<FixedAngleCamera>();
            world.register_component::<CameraShake>();
            world.register_component::<CameraShakeRuntime>();
            world.register_component::<Player>();
            world.register_component::<PlayerRuntime>();
            world.register_component::<PlayerStart>();
            world.register_component::<GameStart>();
            world.register_component::<DespawnOnExit>();
            world.register_component::<Saved>();
            world.register_component::<Interactable>();
            world.register_component::<InteractableRuntime>();
            world.register_component::<Interactor>();
            world.register_component::<InteractorOverrides>();
            world.register_component::<InteractorRuntime>();
            world.register_component::<KinematicMover>();
            world.register_component::<KinematicMoverRuntime>();
            world.register_component::<FallRespawn>();
            world.register_component::<FallRespawnPending>();
        }
        _ => {}
    }
}
