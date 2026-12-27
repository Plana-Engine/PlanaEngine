//! Components of the engine modules that are not ported and of the games, written by `generate_components.py` from
//! what the C++ engine says of them.
#![allow(clippy::all, clippy::pedantic, dead_code, unused_imports)]
use std::collections::BTreeMap;

use plana_anim::components::*;
use plana_core::json::Json;
use plana_core::math::*;
use plana_core::reflect::{FieldFilter, FieldValue};
use plana_core::string_id::StringId;
use plana_world::components::*;
use plana_world::entity::EntityRef;
use plana_world::weather::Weather;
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
        pub action: StringId,
        #[doc = "Localization string-table key shown while this option is selected"]
        pub prompt: String,
        #[doc = "Player input action that triggers this option"]
        pub input_action: StringId,
        #[doc = "Available, Disabled (shown with DisabledReason) or Hidden"]
        pub availability: choices::Availability,
        #[doc = "Localization string-table key shown when Availability is Disabled"]
        pub disabled_reason: String,
        #[doc = "Higher priority options sort ahead and are selected first"]
        pub priority: i32,
        #[doc = "Zero completes at once; above zero runs over fixed ticks"]
        #[field(at_least = 0.0)]
        pub duration_sec: f32,
        #[doc = "Hold requires keeping the input down; Toggle runs after one press"]
        pub input_mode: choices::InputMode,
        #[doc = "When several interactors complete this action on the same tick, only the first gets it"]
        pub once_per_tick: bool,
        #[doc = "True rejects targets blocked by solid world geometry"]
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

pub fn register(world: &mut World, module: &str) {
    match module {
        "showcase" => {
            world.register_component::<ClothRuntime>();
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
            world.register_component::<ClothRuntime>();
        }
        "horror_sample" => {
            world.register_component::<ClothRuntime>();
        }
        "third_person_sample" => {
            world.register_component::<ClothRuntime>();
        }
        _ => {}
    }
}
