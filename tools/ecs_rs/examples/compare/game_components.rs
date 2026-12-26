//! Components of the other engine modules and of the games, written by a script from what the C++ engine says of them.
#![allow(clippy::all, clippy::pedantic)]
use plana_ecs::asset_path::{AnimationClipPath, AnimationGraphPath, AvatarPath, BehaviorPath, ColorLutPath, MaterialPath, MeshPath, ParticleEffectPath, PrefabPath, ScenePath, SeaShorePath, SkeletonPath, SoundCuePath, UiScreenPath, WaterFlowPath};
use plana_ecs::components::*;
use plana_ecs::entity::EntityRef;
use plana_ecs::json::Json;
use plana_ecs::math::{Quat, Vec2, Vec3, WorldPosition};
use plana_ecs::reflect::FieldValue;
use plana_ecs::string_id::StringId;
use plana_ecs::world::World;
use plana_ecs::{Component, Reflect};

fn read<T: FieldValue>(text: &str) -> T {
    T::from_json(&Json::parse(text.as_bytes()).unwrap()).unwrap()
}

pub mod choices {
    use plana_ecs::NamedEnum;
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
    pub enum TargetState {
        #[default]
        Grounded,
        Jumping,
        CustomState,
        Ragdoll,
        GetUpFront,
        GetUpBack,
    }
    #[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
    pub enum State {
        #[default]
        Grounded,
        Jumping,
        Falling,
        Crouching,
        ExternalControl,
        Ragdoll,
        RecoveringFromRagdoll,
    }
    #[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
    pub enum GroundSurface {
        #[default]
        Default,
        Asphalt,
        Concrete,
        Dirt,
        Grass,
        Gravel,
        Sand,
        Metal,
        Wood,
        Glass,
        Water,
        Ice,
        Rubber,
        Character,
    }
    #[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
    pub enum Shape {
        #[default]
        Box,
        Sphere,
        Capsule,
        Cylinder,
        ConvexHull,
        StaticTriangleMesh,
    }
    #[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
    pub enum FogBeamMethod {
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
    #[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
    pub enum Status {
        #[default]
        Idle,
        Moving,
        Arrived,
        Unreachable,
    }
    #[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
    pub enum StateChoice {
        #[default]
        Inactive,
        ActivePhysics,
        RecoveringFront,
        RecoveringBack,
    }
    #[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
    pub enum MotionKind {
        #[default]
        Static,
        Kinematic,
        Dynamic,
    }
    #[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
    pub enum Kind {
        #[default]
        Clear,
        Cloudy,
        Overcast,
        Fog,
        Rain,
        Storm,
        Snow,
        Blizzard,
        Sandstorm,
    }
}

#[doc = "What a weather is made of"]
#[derive(Clone, Debug, Reflect)]
pub struct WeatherConditions {
    #[doc = "The color that light takes inside the clouds; its brightness does not count"]
    #[field(default = read("[0.72, 0.98, 1.45]"), linear_color)]
    pub cloud_color: Vec3,
    #[doc = "Share of the sky that clouds hide (0 = none, 1 = closed); they dim the sun by the same share"]
    #[field(range(0.0, 1.0))]
    pub cloud_cover_ratio: f32,
    #[doc = "Share of the daylight that comes through the clouds"]
    #[field(default = 0.5, range(0.0, 1.0))]
    pub cloud_transmittance_ratio: f32,
    #[doc = "Blown sand per meter; one sees about 3.9 / density meters far"]
    #[field(at_least = 0.0, step = 0.001)]
    pub dust_density_per_m: f32,
    #[doc = "Fog per meter; one sees about 3.9 / density meters far"]
    #[field(at_least = 0.0, step = 0.001)]
    pub fog_density_per_m: f32,
    #[doc = "Lightning flashes per second, on average"]
    #[field(at_least = 0.0)]
    pub lightnings_per_sec: f32,
    #[doc = "Rainfall in mm per hour (light 2, moderate 8, violent 50)"]
    #[field(at_least = 0.0)]
    pub rain_per_hour_mm: f32,
    #[doc = "Snowfall in mm of melted water per hour (light 1, heavy 5)"]
    #[field(at_least = 0.0)]
    pub snow_per_hour_mm: f32,
    #[doc = "Wind that this weather adds to the scene's, in meters per second"]
    #[field(at_least = 0.0)]
    pub wind_speed_mps: f32,
}

#[doc = "A game countdown a system advances with the tick's time"]
#[derive(Clone, Debug, Reflect)]
pub struct GameTimer {
    #[field(default = 2.0, at_least = 0.001)]
    pub duration_sec: f32,
    #[field(read_only, at_least = 0.0)]
    pub elapsed_sec: f32,
    pub repeating: bool,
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

#[doc = "UI showcase: a value of the thing on the bench"]
#[derive(Clone, Debug, Reflect)]
pub struct BenchStat {
    #[doc = "Its text is the key stat.<Name>"]
    pub name: StringId,
    #[doc = "Without any part, 0 to 1"]
    pub value: f32,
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
    pub one_taker_per_tick: bool,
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
    #[field(default = read("\"Available\""))]
    pub availability: choices::Availability,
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

#[doc = "UI showcase: where the camera stands for a tab, seen from the hero"]
#[derive(Clone, Debug, Reflect)]
pub struct RosterView {
    pub tab: StringId,
    pub eye: Vec3,
    pub look_at: Vec3,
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

#[doc = "An NPC's controller: the entity it steers now (like Player.Controlled); it keeps the decisions, the controlled entity its senses and legs."]
#[derive(Clone, Debug, Reflect, Component)]
pub struct AiController {
    #[doc = "Uuid of the entity this controller steers now; unset = none"]
    #[field(default = read("\"00000000-0000-0000-0000-000000000000\""))]
    pub controlled: EntityRef,
}

#[doc = "What the animation keeps for one entity between ticks (runtime only): loaded clips, joint indices, rigs"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(runtime_of = SkinnedMesh)]
pub struct AnimationCacheRuntime {
}

#[doc = "The Animator plays one clip (posed characters, timelines)"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(SkinnedMesh, Animator))]
pub struct AnimationClipPlayer {
    #[doc = "Clip the Animator plays"]
    pub clip_asset_path: AnimationClipPath,
    #[doc = "Wrap clip playback at duration boundary"]
    #[field(default = true)]
    pub looping: bool,
}

#[doc = "The Animator plays an animation graph (locomotion blend space or motion matching, states, actions)"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(SkinnedMesh, Animator), conflicts_with(AnimationClipPlayer))]
pub struct AnimationGraphPlayer {
    #[doc = "Animation graph file (*.animgraph.json), e.g. engine://animation_graphs/humanoid_blend_space.animgraph.json"]
    pub graph: AnimationGraphPath,
    #[doc = "Graph state kept while grounded (empty = locomotion blend space); actions, jumps and ragdoll play over it"]
    pub custom_state_name: StringId,
    #[doc = "Clip played for CustomStateName when the graph has no state of that name"]
    pub override_clip_path: AnimationClipPath,
}

#[doc = "Playback speed, clock, state transitions, upper-body layer and root motion of the entity's clip or graph player"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(root_only, requires(SkinnedMesh))]
pub struct Animator {
    #[doc = "Animation playback rate multiplier"]
    #[field(default = 1.0)]
    pub playback_speed_scale: f32,
    #[doc = "Clip time the entity starts at (its animation clock begins here)"]
    pub start_time_sec: f32,
    #[doc = "State change: seconds for the offset to the old pose to halve (0 = cut)"]
    #[field(default = 0.05)]
    pub transition_half_life_sec: f32,
    #[doc = "Upper-body masked/additive layer: a clip path, or an upper body layer of the graph player's graph"]
    pub upper_body_action: StringId,
    #[doc = "Upper-body layer blend weight [0..1]"]
    pub upper_body_weight: f32,
    #[doc = "Extract horizontal root displacement from clip"]
    pub enable_root_motion: bool,
    #[doc = "Advance animation time on fixed ticks"]
    #[field(default = true)]
    pub playing: bool,
}

#[doc = "Carried animation state (runtime only): state machine, transition pose, root motion"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(runtime_of = SkinnedMesh)]
pub struct AnimatorRuntime {
    pub action_state_name: StringId,
    #[field(default = read("\"Grounded\""))]
    pub target_state: choices::TargetState,
    pub target_custom_state_name: StringId,
    pub upper_body_action_name: StringId,
    pub upper_body_action_weight: f32,
    pub target_upper_body_action: StringId,
    pub target_upper_body_weight: f32,
    pub current_time_sec: f32,
    pub normalized_phase: f32,
    pub clock_started: bool,
    pub upper_body_time_sec: f32,
    pub blink_timer_sec: f32,
    pub external_drive_applied: bool,
    pub external_clip_path: String,
    pub external_time_sec: f32,
    pub state_initialized: bool,
    #[field(default = read("\"Grounded\""))]
    pub active_state: choices::TargetState,
    pub active_custom_state_name: StringId,
    pub state_local_time_sec: f32,
    #[field(default = -1)]
    pub state_moving_clip: i32,
    pub active_upper_body_action: StringId,
    pub ragdoll_driven: bool,
    pub teleport_serial: u32,
    pub pending_inertialization: bool,
    pub only_seen_small: bool,
    pub accumulated_throttle_sec: f32,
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

#[doc = "Moves the AI controller through the states of a behavior file, on what its controlled entity perceives"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(AiController))]
pub struct Behavior {
    #[doc = "The .behavior.json file"]
    pub behavior: BehaviorPath,
}

#[doc = "The entity's behavior state (runtime only)"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(runtime_of = Behavior)]
pub struct BehaviorRuntime {
    pub state: StringId,
    pub state_sec: f32,
    pub since_seen_sec: f32,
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

#[doc = "Capsule character movement (Jolt CharacterVirtual): wall sliding, steps, slope limit"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(root_only, requires(Transform))]
pub struct CharacterController {
    #[field(default = true)]
    pub enabled: bool,
    #[field(default = 0.35, range(0.08, 2.0), step = 0.01)]
    pub capsule_radius_m: f32,
    #[field(default = 0.55, range(0.1, 3.0), step = 0.01)]
    pub standing_capsule_half_height_m: f32,
    #[field(default = 0.25, range(0.05, 3.0), step = 0.01)]
    pub crouch_capsule_half_height_m: f32,
    #[field(default = 75.0, at_least = 5.0, step = 1.0)]
    pub character_mass_kg: f32,
    #[field(default = 950.0, at_least = 10.0, step = 10.0)]
    pub max_push_strength_n: f32,
    #[doc = "False lets other characters walk through it, for crowds that must pass a narrow way"]
    #[field(default = true)]
    pub collides_with_characters: bool,
    #[field(default = 1.6, at_least = 0.0, step = 0.05)]
    pub walk_speed_mps: f32,
    #[field(default = 4.0, at_least = 0.0, step = 0.05)]
    pub sprint_speed_mps: f32,
    #[field(default = 1.6, at_least = 0.0, step = 0.05)]
    pub crouch_speed_mps: f32,
    #[field(default = 34.0, at_least = 0.0, step = 0.5)]
    pub ground_acceleration_mps2: f32,
    #[doc = "Above 0: seconds to reach the asked speed, slow or fast; replaces GroundAccelerationMps2"]
    #[field(at_least = 0.0, step = 0.05)]
    pub ground_full_speed_sec: f32,
    #[field(default = 28.0, at_least = 0.0, step = 0.5)]
    pub ground_deceleration_mps2: f32,
    #[field(default = 10.0, at_least = 0.0, step = 0.5)]
    pub air_control_acceleration_mps2: f32,
    #[field(at_least = 0.0, step = 0.5)]
    pub ground_turn_friction_per_sec: f32,
    pub face_before_accelerating: bool,
    #[field(default = 5.4, at_least = 0.0, step = 0.05)]
    pub jump_velocity_mps: f32,
    #[field(default = 0.12, at_least = 0.0, step = 0.01)]
    pub coyote_time_sec: f32,
    #[field(default = 0.12, at_least = 0.0, step = 0.01)]
    pub jump_buffer_time_sec: f32,
    #[field(at_least = 0.0, step = 0.01)]
    pub jump_takeoff_delay_sec: f32,
    #[field(default = 1.25, at_least = 0.0, step = 0.05)]
    pub gravity_scale: f32,
    #[field(default = 45.0, range(15.0, 80.0), step = 0.5)]
    pub max_slope_angle_deg: f32,
    #[doc = "Height the capsule is lifted to get over a step; its round foot climbs about 0.1 m more, so a step that must block has to be higher than that"]
    #[field(default = 0.42, at_least = 0.0, step = 0.01)]
    pub max_step_height_m: f32,
    #[field(default = 0.45, at_least = 0.0, step = 0.01)]
    pub stick_to_floor_step_down_m: f32,
    #[field(default = 0.1, at_least = 0.0, step = 0.01)]
    pub perch_radius_m: f32,
    #[field(default = 540.0, at_least = 0.0, step = 5.0)]
    pub turn_speed_deg_per_sec: f32,
    #[field(range(0.0, 1.0), step = 0.05)]
    pub turn_follows_animation_blend: f32,
}

#[doc = "Character movement physics produced (runtime only, added by physics): state, velocity, ground, timers"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(runtime_of = CharacterController)]
pub struct CharacterControllerRuntime {
    #[field(default = read("\"Grounded\""))]
    pub state: choices::State,
    pub velocity_mps: Vec3,
    #[doc = "Velocity of the ground that carries it, a lift or a moving platform"]
    pub ground_velocity_mps: Vec3,
    #[doc = "Speed over the ground it stands on"]
    pub horizontal_speed_mps: f32,
    pub is_grounded: bool,
    #[field(default = read("\"Default\""))]
    pub ground_surface: choices::GroundSurface,
    pub coyote_timer_sec: f32,
    pub jump_buffer_timer_sec: f32,
    pub jump_takeoff_timer_sec: f32,
    pub using_crouch_shape: bool,
    #[doc = "Flies from a CharacterLaunchRequest and has not landed yet; root motion does not move it"]
    pub is_launched: bool,
    pub blocked_velocity_mps: Vec3,
}

#[doc = "While present, physics leaves the character alone and other gameplay logic moves its Transform"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(CharacterController))]
pub struct CharacterExternalControl {
}

#[doc = "Where the game or an AI asks a character to move this tick (physics reads it; none: it stands still)"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(CharacterController))]
pub struct CharacterMoveInput {
    #[field(transient)]
    pub move_input: Vec2,
    #[field(transient)]
    pub reference_yaw_rad: f32,
    #[field(default = 1.6, transient, at_least = 0.0, step = 0.05)]
    pub move_speed_mps: f32,
    #[field(transient)]
    pub crouch: bool,
}

#[doc = "Collision shape, physics layer, and SurfaceType material tag"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(root_only, requires(Transform))]
pub struct Collider {
    #[doc = "Geometric collision shape"]
    #[field(default = read("\"Box\""))]
    pub shape: choices::Shape,
    #[doc = "Named collision layer from physics_layers tuning"]
    #[field(default = read("\"default\""))]
    pub layer: StringId,
    #[doc = "Box unscaled half-extents [hx, hy, hz] (multiplied by Transform.Scale)"]
    #[field(default = read("[0.5, 0.5, 0.5]"), at_least = 0.0, step = 0.01)]
    pub half_extents_m: Vec3,
    #[doc = "Sphere, Capsule, or Cylinder radius in meters"]
    #[field(default = 0.5, at_least = 0.0, step = 0.01)]
    pub radius_m: f32,
    #[doc = "Capsule cylindrical segment half-height or Cylinder half-height in meters"]
    #[field(default = 0.5, at_least = 0.0, step = 0.01)]
    pub half_height_m: f32,
    #[doc = "Shape center offset in local entity space"]
    pub local_offset_m: Vec3,
    #[doc = "Shape orientation offset, degrees [pitch, yaw, roll]"]
    pub local_rotation: Quat,
    #[doc = "Physical material SurfaceType shared with audio and VFX"]
    #[field(default = read("\"Default\""))]
    pub surface: choices::GroundSurface,
    #[doc = "Explicit friction (>= 0) or -1.0 to inherit from the surface_materials tuning"]
    #[field(default = -1.0, at_least = -1.0, step = 0.01)]
    pub override_friction: f32,
    #[doc = "Explicit restitution [0..1] or -1.0 to inherit from the surface_materials tuning"]
    #[field(default = -1.0, range(-1.0, 1.0), step = 0.01)]
    pub override_restitution: f32,
    #[doc = "Mesh for ConvexHull or StaticTriangleMesh shapes: cooked mesh key or built-in engine://primitives/<shape>"]
    pub mesh_asset_path: MeshPath,
    #[doc = "Enable collision shape"]
    #[field(default = true)]
    pub enabled: bool,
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

#[doc = "VRM / Humanoid facial morph target preset weights & auto-blink"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(SkinnedMesh))]
pub struct Expression {
    #[doc = "Happy / Smile expression weight [0..1]"]
    pub happy_weight: f32,
    #[doc = "Angry expression weight [0..1]"]
    pub angry_weight: f32,
    #[doc = "Sad expression weight [0..1]"]
    pub sad_weight: f32,
    #[doc = "Relaxed expression weight [0..1]"]
    pub relaxed_weight: f32,
    #[doc = "Surprised expression weight [0..1]"]
    pub surprised_weight: f32,
    #[doc = "Manual eye blink weight [0..1]"]
    pub blink_weight: f32,
    #[doc = "Vowel 'Aa' mouth opening weight [0..1]"]
    pub aa_weight: f32,
    #[doc = "Vowel 'Ih' lip-sync weight [0..1]"]
    pub ih_weight: f32,
    #[doc = "Vowel 'Ou' lip-sync weight [0..1]"]
    pub ou_weight: f32,
    #[doc = "Vowel 'Ee' lip-sync weight [0..1]"]
    pub ee_weight: f32,
    #[doc = "Vowel 'Oh' lip-sync weight [0..1]"]
    pub oh_weight: f32,
    #[doc = "Enable deterministic periodic eye blinking"]
    #[field(default = true)]
    pub auto_blink_enabled: bool,
    #[doc = "Time between automatic blinks, in seconds"]
    #[field(default = 3.8, at_least = 0.4)]
    pub blink_interval_sec: f32,
    #[doc = "Duration of a single blink pulse (seconds)"]
    #[field(default = 0.14)]
    pub blink_duration_sec: f32,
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
    pub fog_enabled: bool,
    #[field(range(0.0, 10.0), slider(0.0, 0.2))]
    pub fog_density_per_m: f32,
    #[field(range(0.0, 10.0), slider(0.0, 0.2))]
    pub fog_height_density_per_m: f32,
    #[field(slider(-50.0, 50.0))]
    pub fog_base_height_m: f64,
    #[field(default = 0.5, range(0.0, 100.0), slider(0.0, 2.0))]
    pub fog_height_falloff_per_m: f32,
    #[field(default = read("[1.0, 1.0, 1.0]"), linear_color)]
    pub fog_albedo: Vec3,
    #[field(default = 0.3, advanced, range(-0.95, 0.95))]
    pub fog_anisotropy: f32,
    #[field(default = 1.0, range(0.0, 100.0), slider(0.0, 10.0))]
    pub fog_sun_scatter_scale: f32,
    #[field(default = 1.0, advanced, range(0.0, 100.0))]
    pub fog_local_light_scatter_scale: f32,
    #[field(advanced)]
    pub fog_ambient_radiance_nits: Vec3,
    #[field(default = 64.0, range(1.0, 2000.0), slider(1.0, 500.0))]
    pub fog_max_distance_m: f32,
    #[field(default = 8, advanced, range(4.0, 32.0))]
    pub fog_froxel_tile_size_pixels: u32,
    #[field(default = 48, advanced, range(8.0, 256.0))]
    pub fog_froxel_slices: u32,
    #[field(default = 0.85, advanced, range(0.0, 0.98))]
    pub fog_temporal_blend: f32,
    pub fog_spot_beams_enabled: bool,
    #[field(default = 8, advanced, range(0.0, 64.0))]
    pub fog_beam_max_lights: u32,
    #[field(default = 24, advanced, range(4.0, 128.0))]
    pub fog_beam_steps: u32,
    #[doc = "How beams are drawn: Analytic (default) or Raymarch (quality reference)"]
    #[field(default = read("\"Analytic\""), advanced)]
    pub fog_beam_method: choices::FogBeamMethod,
}

#[doc = "The ground under the feet of a character that an animation graph moves"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(runtime_of = AnimationGraphPlayer)]
pub struct FootPlacementRuntime {
    #[doc = "foot IK targets are valid this tick"]
    pub active: bool,
    #[doc = "2-bone foot IK blend weight [0..1]"]
    pub weight: f32,
    #[doc = "vertical pelvis offset in meters for stair/slope foot reach"]
    pub pelvis_height_offset_m: f32,
    #[doc = "ground under the left foot in character model space"]
    pub left_foot_ground_model_m: Vec3,
    #[doc = "ground under the right foot in character model space"]
    pub right_foot_ground_model_m: Vec3,
    #[doc = "raycast left foot ground normal in model space"]
    #[field(default = read("[0.0, 1.0, 0.0]"))]
    pub left_foot_model_normal: Vec3,
    #[doc = "raycast right foot ground normal in model space"]
    #[field(default = read("[0.0, 1.0, 0.0]"))]
    pub right_foot_model_normal: Vec3,
}

#[doc = "Starts the game in this scene: the first tick enters the game's initial state (its title, for example). A scene without one stays in no game state until the game asks for one."]
#[derive(Clone, Debug, Reflect, Component)]
pub struct GameStart {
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

#[doc = "Two-bone left / right hand IK toward model-space targets"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(SkinnedMesh, Animator))]
pub struct HandIk {
    #[doc = "Left hand 2-bone IK target in model space"]
    #[field(default = read("[-0.18, 1.02, -0.42]"), transient)]
    pub left_target_model_m: Vec3,
    #[doc = "Right hand 2-bone IK target in model space"]
    #[field(default = read("[0.18, 1.02, -0.42]"), transient)]
    pub right_target_model_m: Vec3,
    #[doc = "Left elbow pole-vector hint direction in model space"]
    #[field(default = read("[-0.45, -0.8, 0.38]"))]
    pub left_pole_model_direction: Vec3,
    #[doc = "Right elbow pole-vector hint direction in model space"]
    #[field(default = read("[0.45, -0.8, 0.38]"))]
    pub right_pole_model_direction: Vec3,
    #[doc = "Hand 2-bone IK blend weight [0..1]; 0 turns it off"]
    pub weight: f32,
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
    pub stats: Vec<HeroStat>,
    pub skill_points: u32,
    pub skills: Vec<HeroSkill>,
    #[doc = "The Kind of the HeroGear it holds"]
    pub gear: StringId,
    pub lines: Vec<HeroLine>,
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
    pub actions: Vec<InteractionActionItem>,
    #[doc = "Optional exclusive slots for multi-user contention or seating"]
    pub slots: Vec<InteractionSlotItem>,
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
    pub slots: Vec<InteractionSlotStateItem>,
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
    pub cycle_action: StringId,
    #[doc = "Accessibility option turning Hold timed actions into Toggle while keeping DurationSec"]
    pub toggle_sustained_interactions: bool,
    #[doc = "True cancels active sustained progress when simulation pauses; false freezes it"]
    pub cancel_on_pause: bool,
}

#[doc = "Per-tick game overrides for the interactor's candidate target"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Interactor))]
pub struct InteractorAffordances {
    #[field(default = read("\"00000000-0000-0000-0000-000000000000\""), transient)]
    pub target: EntityRef,
    #[field(transient)]
    pub overrides: Vec<InteractionOverrideItem>,
}

#[doc = "Candidate, evaluated options, selection and sustained progress of an Interactor (runtime only)"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(runtime_of = Interactor)]
pub struct InteractorRuntime {
    #[field(default = read("\"00000000-0000-0000-0000-000000000000\""))]
    pub candidate: EntityRef,
    #[field(default = read("\"00000000-0000-0000-0000-000000000000\""))]
    pub focused: EntityRef,
    pub options: Vec<InteractionOptionItem>,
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
#[component(runtime_of = KinematicMover)]
pub struct KinematicMoverRuntime {
    pub rest_position: WorldPosition,
    pub rest_rotation: Quat,
    pub from_position: WorldPosition,
    pub from_rotation: Quat,
    pub to_position: WorldPosition,
    pub to_rotation: Quat,
    pub move_progress_fraction: f32,
    pub moving: bool,
    pub has_rest: bool,
}

#[doc = "The SkinnedMesh shows the pose of Leader (an outfit part following the body), sharing its bone palette"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(SkinnedMesh))]
pub struct LeaderPose {
    #[doc = "Entity (Uuid) whose pose and bone palette this one shows (zero copy; skeletons must match)"]
    #[field(default = read("\"00000000-0000-0000-0000-000000000000\""))]
    pub leader: EntityRef,
}

#[doc = "Showcase: buttons that switch between the scenes of one level"]
#[derive(Clone, Debug, Reflect, Component)]
pub struct LevelVariants {
    pub screen: UiScreenPath,
    pub variants: Vec<LevelVariant>,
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

#[doc = "Axes a RigidBody's body may not move or turn along (without it every axis is free)"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(RigidBody))]
pub struct LockedAxes {
    #[doc = "Keep the body from moving along world X"]
    pub lock_translation_x: bool,
    #[doc = "Keep the body from moving along world Y"]
    pub lock_translation_y: bool,
    #[doc = "Keep the body from moving along world Z"]
    pub lock_translation_z: bool,
    #[doc = "Keep the body from turning about world X"]
    pub lock_rotation_x: bool,
    #[doc = "Keep the body from turning about world Y"]
    pub lock_rotation_y: bool,
    #[doc = "Keep the body from turning about world Z"]
    pub lock_rotation_z: bool,
}

#[doc = "Posture and movement the character's physics leaves it in, for its animation (runtime only)"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(runtime_of = Animator)]
pub struct LocomotionInputRuntime {
    #[doc = "Posture"]
    #[field(default = read("\"Grounded\""))]
    pub posture: choices::TargetState,
    #[doc = "The feet stand on the ground"]
    #[field(default = true)]
    pub on_ground: bool,
    #[doc = "Ground speed"]
    pub locomotion_speed_mps: f32,
    #[doc = "Local ground velocity: x right, y = local z (forward is -y)"]
    pub local_move_velocity_xz_mps: Vec2,
    #[doc = "Local move input"]
    pub local_move_input: Vec2,
    #[doc = "Speed that the move input asks for"]
    pub asked_speed_mps: f32,
    #[doc = "The mover crouches"]
    pub crouching: bool,
}

#[doc = "Head / neck / chest look-at IK toward a world point"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(SkinnedMesh, Animator))]
pub struct LookAtIk {
    #[doc = "WorldPosition64 target point"]
    #[field(default = read("[0.0, 1.6, -5.0]"))]
    pub target_world: WorldPosition,
    #[doc = "Look-at IK blend weight [0..1]; 0 turns it off"]
    pub weight: f32,
    #[doc = "Maximum horizontal head look-at cone angle (deg)"]
    #[field(default = 75.0)]
    pub max_yaw_deg: f32,
    #[doc = "Maximum vertical head look-at cone angle (deg)"]
    #[field(default = 50.0)]
    pub max_pitch_deg: f32,
}

#[doc = "Walks the entity's character along the navigation mesh where a NavigationMoveRequest sends it"]
#[derive(Clone, Debug, Reflect, Component)]
pub struct NavigationAgent {
    #[doc = "How close to the destination counts as there"]
    #[field(default = 0.3, at_least = 0.009999999776482582)]
    pub arrive_distance_m: f32,
}

#[doc = "Where a navigation agent is going and the way it found (runtime only)"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(runtime_of = NavigationAgent)]
pub struct NavigationAgentRuntime {
    #[field(default = read("\"Idle\""))]
    pub status: choices::Status,
    pub destination: WorldPosition,
    pub corners: Vec<WorldPosition>,
    pub next_corner: u32,
    pub planned_mesh_version: Option<u64>,
    pub progress_from_m: f32,
    pub since_progress_sec: f32,
    pub replanned_when_stuck: bool,
}

#[doc = "Blocks walking inside a world-axis box centered at the entity's global position"]
#[derive(Clone, Debug, Reflect, Component)]
pub struct NavigationObstacle {
    #[doc = "World half-extents in meters, independent of rotation and scale"]
    #[field(default = read("[0.5, 0.5, 0.5]"), at_least = 0.0)]
    pub half_extents_m: Vec3,
}

#[doc = "Gives the scene a navigation mesh, built from its static colliders when the scene starts"]
#[derive(Clone, Debug, Reflect, Component)]
pub struct NavigationSurface {
}

#[doc = "Lets Perception entities see the entity"]
#[derive(Clone, Debug, Reflect, Component)]
pub struct Perceivable {
    #[doc = "Height above the entity's origin of the point an observer looks at"]
    #[field(default = 1.0)]
    pub center_height_m: f32,
}

#[doc = "Lets the entity see and hear"]
#[derive(Clone, Debug, Reflect, Component)]
pub struct Perception {
    #[doc = "How far it sees"]
    #[field(default = 15.0, at_least = 0.0)]
    pub sight_range_m: f32,
    #[doc = "Half the width of its sight cone around its forward"]
    #[field(default = 45.0)]
    pub sight_half_angle_deg: f32,
    #[doc = "Height of its eyes and ears above the entity's origin"]
    #[field(default = 1.6)]
    pub eye_height_m: f32,
    #[doc = "How much of a noise gets through each collider in the way"]
    #[field(default = 0.5, range(0.0, 1.0))]
    pub wall_pass_fraction: f32,
    #[doc = "The quietest noise it notices, as a fraction of the noise's loudness at its source"]
    #[field(default = 0.1, range(0.0, 1.0))]
    pub hearing_threshold_fraction: f32,
}

#[doc = "What the entity saw and heard this tick (runtime only)"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(runtime_of = Perception)]
pub struct PerceptionRuntime {
    #[field(default = read("\"00000000-0000-0000-0000-000000000000\""))]
    pub seen: EntityRef,
    pub seen_position: WorldPosition,
    pub heard_level_fraction: f32,
    #[field(default = read("\"00000000-0000-0000-0000-000000000000\""))]
    pub heard_source: EntityRef,
    pub heard_position: WorldPosition,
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
    pub controlled: EntityRef,
    #[doc = "input_bindings context this player's input is read in from the next tick on, e.g. on foot or driving"]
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
pub struct PlayerStart {
}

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
    pub motion_blur_enabled: bool,
    #[field(default = 0.5, range(0.0, 1.0))]
    pub motion_blur_shutter_fraction: f32,
    #[field(default = 24.0, advanced, range(1.0, 64.0))]
    pub motion_blur_max_radius_pixels: f32,
    #[field(default = 12, advanced, range(2.0, 32.0))]
    pub motion_blur_sample_count: u32,
    pub bloom_enabled: bool,
    #[field(default = 1.0, at_least = 0.0, slider(0.0, 4.0))]
    pub bloom_threshold_ratio: f32,
    #[field(default = 0.5, advanced, range(0.0, 1.0))]
    pub bloom_soft_knee_ratio: f32,
    #[field(default = 0.06, range(0.0, 4.0))]
    pub bloom_intensity_scale: f32,
    #[field(default = 0.7, range(0.0, 1.0))]
    pub bloom_scatter_fraction: f32,
    #[field(default = 5, advanced, range(1.0, 6.0))]
    pub bloom_mip_count: u32,
    #[field(advanced, range(0.0, 1.0))]
    pub bloom_diffusion_strength: f32,
    #[field(default = 0.8, advanced, range(0.0, 1.0))]
    pub bloom_diffusion_scatter_fraction: f32,
    pub color_grading_enabled: bool,
    #[field(default = read("[1.0, 1.0, 1.0]"), linear_color)]
    pub color_grading_shadow_tint: Vec3,
    #[field(default = read("[1.0, 1.0, 1.0]"), linear_color)]
    pub color_grading_midtone_tint: Vec3,
    #[field(default = read("[1.0, 1.0, 1.0]"), linear_color)]
    pub color_grading_highlight_tint: Vec3,
    #[field(default = 0.25, advanced, range(0.001, 0.499))]
    pub color_grading_shadow_mid_pivot: f32,
    #[field(default = 0.65, advanced, range(0.5, 0.999))]
    pub color_grading_mid_highlight_pivot: f32,
    #[field(default = 1.0, range(0.0, 4.0))]
    pub color_grading_saturation: f32,
    #[field(default = 1.0, range(0.001, 4.0))]
    pub color_grading_contrast: f32,
    pub lut_path: ColorLutPath,
    #[field(default = 1.0, range(0.0, 1.0))]
    pub color_grading_lut_strength: f32,
    pub ao_enabled: bool,
    #[field(default = 0.75, range(0.001, 8.0), slider(0.001, 3.0))]
    pub ao_radius_m: f32,
    #[field(default = 0.6, advanced, range(0.001, 1.0))]
    pub ao_falloff_range_fraction: f32,
    #[field(default = 1.6, range(0.5, 8.0))]
    pub ao_power_exponent: f32,
    #[field(default = 4, advanced, range(1.0, 4.0))]
    pub ao_slice_count: u32,
    #[field(default = 4, advanced, range(1.0, 8.0))]
    pub ao_steps_per_slice: u32,
    #[field(range(0.0, 1.0))]
    pub screen_effects_vignette_strength: f32,
    #[field(default = 0.4, range(0.0, 0.99))]
    pub screen_effects_vignette_start_fraction: f32,
    #[field(range(0.0, 1.0))]
    pub screen_effects_film_grain_strength: f32,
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
    #[field(when_set = 0.5, range(0.0, 1.0))]
    pub motion_blur_shutter_fraction: Option<f32>,
    #[field(when_set = 1.0, at_least = 0.0, slider(0.0, 4.0))]
    pub bloom_threshold_ratio: Option<f32>,
    #[field(when_set = 0.5, advanced, range(0.0, 1.0))]
    pub bloom_soft_knee_ratio: Option<f32>,
    #[field(when_set = 0.06, range(0.0, 4.0))]
    pub bloom_intensity_scale: Option<f32>,
    #[field(when_set = 0.7, range(0.0, 1.0))]
    pub bloom_scatter_fraction: Option<f32>,
    #[field(advanced, range(0.0, 1.0))]
    pub bloom_diffusion_strength: Option<f32>,
    #[field(when_set = 0.8, advanced, range(0.0, 1.0))]
    pub bloom_diffusion_scatter_fraction: Option<f32>,
    #[field(when_set = read::<Vec3>("[1.0, 1.0, 1.0]"), linear_color)]
    pub color_grading_shadow_tint: Option<Vec3>,
    #[field(when_set = read::<Vec3>("[1.0, 1.0, 1.0]"), linear_color)]
    pub color_grading_midtone_tint: Option<Vec3>,
    #[field(when_set = read::<Vec3>("[1.0, 1.0, 1.0]"), linear_color)]
    pub color_grading_highlight_tint: Option<Vec3>,
    #[field(when_set = 0.25, advanced, range(0.001, 0.499))]
    pub color_grading_shadow_mid_pivot: Option<f32>,
    #[field(when_set = 0.65, advanced, range(0.5, 0.999))]
    pub color_grading_mid_highlight_pivot: Option<f32>,
    #[field(when_set = 1.0, range(0.0, 4.0))]
    pub color_grading_saturation: Option<f32>,
    #[field(when_set = 1.0, range(0.001, 4.0))]
    pub color_grading_contrast: Option<f32>,
    #[field(when_set = 0.75, range(0.001, 8.0), slider(0.001, 3.0))]
    pub ao_radius_m: Option<f32>,
    #[field(when_set = 1.6, range(0.5, 8.0))]
    pub ao_power_exponent: Option<f32>,
    #[field(range(0.0, 1.0))]
    pub screen_effects_vignette_strength: Option<f32>,
    #[field(when_set = 0.4, range(0.0, 0.99))]
    pub screen_effects_vignette_start_fraction: Option<f32>,
    #[field(range(0.0, 1.0))]
    pub screen_effects_film_grain_strength: Option<f32>,
}

#[doc = "Humanoid Jolt Ragdoll physical simulation, requested activation, and get-up recovery."]
#[derive(Clone, Debug, Reflect, Component)]
#[component(root_only)]
pub struct Ragdoll {
    #[field(default = true)]
    pub enabled: bool,
    #[field(default = true)]
    pub auto_recover_when_settled: bool,
    #[field(default = 75.0, at_least = 10.0)]
    pub total_mass_kg: f32,
    #[field(default = 0.1, at_least = 0.0)]
    pub linear_damping_per_sec: f32,
    #[field(default = 0.5, at_least = 0.0)]
    pub angular_damping_per_sec: f32,
    #[field(default = 0.68, at_least = 0.0)]
    pub friction: f32,
    #[field(default = 0.06, range(0.0, 1.0))]
    pub restitution: f32,
    #[field(default = 1.5, at_least = 0.0)]
    pub joint_max_friction_torque_nm: f32,
    #[field(default = 0.135, at_least = 0.03)]
    pub pelvis_radius_m: f32,
    #[field(default = 0.145, at_least = 0.03)]
    pub torso_radius_m: f32,
    #[field(default = 0.105, at_least = 0.03)]
    pub head_radius_m: f32,
    #[field(default = 0.055, at_least = 0.02)]
    pub upper_arm_radius_m: f32,
    #[field(default = 0.048, at_least = 0.02)]
    pub lower_arm_radius_m: f32,
    #[field(default = 0.078, at_least = 0.02)]
    pub upper_leg_radius_m: f32,
    #[field(default = 0.062, at_least = 0.02)]
    pub lower_leg_radius_m: f32,
    #[field(default = 32.0, range(5.0, 120.0))]
    pub spine_cone_deg: f32,
    #[field(default = 22.0, range(2.0, 90.0))]
    pub spine_twist_deg: f32,
    #[field(default = 36.0, range(5.0, 120.0))]
    pub neck_cone_deg: f32,
    #[field(default = 35.0, range(2.0, 90.0))]
    pub neck_twist_deg: f32,
    #[field(default = 90.0, range(5.0, 120.0))]
    pub shoulder_cone_deg: f32,
    #[field(default = 42.0, range(2.0, 90.0))]
    pub shoulder_twist_deg: f32,
    #[field(default = 132.0, range(15.0, 160.0))]
    pub elbow_max_bend_deg: f32,
    #[field(default = 50.0, range(5.0, 120.0))]
    pub hip_cone_deg: f32,
    #[field(default = 35.0, range(2.0, 90.0))]
    pub hip_twist_deg: f32,
    #[field(default = 110.0, range(15.0, 160.0))]
    pub knee_max_bend_deg: f32,
    #[field(default = -3.0, range(-20.0, 0.0))]
    pub hinge_min_angle_deg: f32,
    #[field(default = 0.65, range(0.0, 2.0))]
    pub hinge_friction_scale: f32,
    #[field(default = 0.4, range(0.0, 1.0))]
    pub torso_impulse_fraction: f32,
    #[field(default = 0.12, at_least = 0.0)]
    pub fallback_ground_offset_m: f32,
    #[field(default = 0.6, at_least = 0.1)]
    pub min_active_duration_sec: f32,
    #[doc = "The body lies still below this speed, a root mean square over its mass with turning included; one forearm that tips over late hardly counts"]
    #[field(default = 0.2, at_least = 0.05)]
    pub settle_speed_mps: f32,
    #[field(default = 0.5, at_least = 0.05)]
    pub settle_required_duration_sec: f32,
    #[field(default = 0.85, at_least = 0.1)]
    pub get_up_duration_sec: f32,
}

#[doc = "Ragdoll simulation state (runtime only, added by physics): state, timers, limb speed, bounds"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(runtime_of = Ragdoll)]
pub struct RagdollRuntime {
    #[field(default = read("\"Inactive\""))]
    pub state: choices::StateChoice,
    pub active_timer_sec: f32,
    pub settled_timer_sec: f32,
    pub recovery_timer_sec: f32,
    pub max_limb_linear_speed_mps: f32,
    #[field(default = 1.25)]
    pub current_bounds_radius_m: f32,
}

#[doc = "UI showcase: the results of a round and how they come in"]
#[derive(Clone, Debug, Reflect, Component)]
pub struct Report {
    pub lines: Vec<ReportLine>,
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

#[doc = "Jolt double-precision rigid body simulation component"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(root_only, requires(Collider, Transform))]
pub struct RigidBody {
    #[doc = "Static, Kinematic, or Dynamic simulation behavior"]
    #[field(default = read("\"Dynamic\""))]
    pub motion_kind: choices::MotionKind,
    #[doc = "Body mass in kilograms"]
    #[field(default = 25.0, at_least = 0.05, step = 0.1)]
    pub mass_kg: f32,
    #[doc = "Linear velocity damping factor"]
    #[field(default = 0.05, range(0.0, 1.0), step = 0.01)]
    pub linear_damping_per_sec: f32,
    #[doc = "Angular velocity damping factor"]
    #[field(default = 0.05, range(0.0, 1.0), step = 0.01)]
    pub angular_damping_per_sec: f32,
    #[doc = "Gravity multiplier (1.0 = normal, 0.0 = weightless)"]
    #[field(default = 1.0)]
    pub gravity_factor: f32,
    #[doc = "Allow body to sleep when stationary"]
    #[field(default = true)]
    pub allow_sleeping: bool,
    #[doc = "Enable LinearCast CCD to prevent high-speed tunneling"]
    pub continuous_collision_detection: bool,
    #[doc = "World-space linear velocity [vx, vy, vz] in m/s a dynamic body starts with (its velocity after that is RigidBodyRuntime; change it with SetBodyVelocityRequest); at most 500 m/s"]
    pub initial_linear_velocity_mps: Vec3,
    #[doc = "World-space angular velocity [wx, wy, wz] in rad/s a dynamic body starts with; at most 47 rad/s"]
    pub initial_angular_velocity_rad_per_sec: Vec3,
    #[doc = "Whether this rigid body participates in physics simulation"]
    #[field(default = true)]
    pub enabled: bool,
}

#[doc = "The velocity physics gives a rigid body each step (runtime only, added by physics)"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(runtime_of = RigidBody)]
pub struct RigidBodyRuntime {
    #[doc = "World-space linear velocity [vx, vy, vz] in m/s"]
    pub linear_velocity_mps: Vec3,
    #[doc = "World-space angular velocity [wx, wy, wz] in rad/s"]
    pub angular_velocity_rad_per_sec: Vec3,
    #[doc = "Physics has made the body: a body made again keeps these velocities"]
    pub had_body: bool,
}

#[doc = "Running water baked over a terrain model; place it where the terrain is"]
#[derive(Clone, Debug, Reflect, Component)]
pub struct River {
    #[doc = "Key of the cooked .water.json, such as game://water/stream.water.json"]
    pub flow: WaterFlowPath,
}

#[doc = "The loaded flow of a river and what it wets"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(runtime_of = River)]
pub struct RiverRuntime {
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
    pub views: Vec<RosterView>,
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
pub struct Saved {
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

#[doc = "Open water with wind waves that run along the entity's -Z; its height is the tide"]
#[derive(Clone, Debug, Reflect, Component)]
pub struct Sea {
    #[doc = "Half the size of the surface along the entity's X and Z"]
    #[field(default = read("[2000.0, 2000.0]"))]
    pub half_extents_xz_m: Vec2,
    #[doc = "From the still surface down to the bottom; shallow water makes lower waves"]
    #[field(default = 20.0, at_least = 0.1)]
    pub depth_m: f32,
    #[doc = "Wind that raised the waves: 4 is a light breeze, 8 fresh, 15 near a gale"]
    #[field(default = 8.5, at_least = 0.5)]
    pub wind_speed_mps: f32,
    #[doc = "How far the wind blew over open water; a longer way makes higher and longer waves"]
    #[field(default = 45000.0, at_least = 100.0)]
    pub fetch_m: f32,
    #[doc = "Cooked material key; its shader reads the waves. Empty: the sea moves things but is not seen"]
    pub material: MaterialPath,
}

#[doc = "The waves of the sea at this tick"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(runtime_of = Sea)]
pub struct SeaRuntime {
}

#[doc = "A beach the waves of the sea run up; place it where its terrain is"]
#[derive(Clone, Debug, Reflect, Component)]
pub struct SeaShore {
    #[doc = "Key of the cooked .shore.json, such as game://water/beach.shore.json"]
    pub shore: SeaShorePath,
}

#[doc = "The loaded beach"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(runtime_of = SeaShore)]
pub struct SeaShoreRuntime {
}

#[doc = "Makes the collider a trigger volume: blocks nothing, reports what comes in and goes out"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Collider))]
pub struct Sensor {
    #[doc = "Physics layers this sensor reports (empty = characters and moving non-sensor bodies on collidable layers)"]
    pub detect_layers: Vec<StringId>,
}

#[doc = "What is inside the sensor after the last step"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(runtime_of = Sensor)]
pub struct SensorRuntime {
    #[doc = "Entities inside, sorted"]
    pub inside: Vec<EntityRef>,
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

#[doc = "Skinning of the entity's Mesh (a skinned model): skeleton and humanoid avatar"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Mesh))]
pub struct SkinnedMesh {
    #[doc = "Logical cooked skeleton path"]
    pub skeleton_asset_path: SkeletonPath,
    #[doc = "Optional .avatar.json path (auto-resolved from skeleton if empty)"]
    pub avatar_asset_path: AvatarPath,
}

#[doc = "What the animation shows this tick (runtime only): skinning matrices, morph weights, avatar"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(runtime_of = SkinnedMesh)]
pub struct SkinnedMeshRuntime {
    pub shows_leader_pose: bool,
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

#[doc = "Optional VRM SpringBone secondary physics (hair / cloth / accessories) multipliers"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(SkinnedMesh))]
pub struct SpringBone {
    #[doc = "Simulate the cooked avatar spring bone chains for this entity"]
    #[field(default = true)]
    pub enabled: bool,
    #[doc = "Multiplier on the global springbone wind field force"]
    #[field(default = 1.0)]
    pub wind_scale: f32,
    #[doc = "Multiplier on per-joint stiffness toward the animated rest direction"]
    #[field(default = 1.0)]
    pub stiffness_scale: f32,
    #[doc = "Multiplier on per-joint gravity power"]
    #[field(default = 1.0)]
    pub gravity_scale: f32,
    #[doc = "Multiplier on per-joint drag force"]
    #[field(default = 1.0)]
    pub drag_scale: f32,
    #[doc = "Multiplier on the share of a chain anchor's (head / hips) motion that turns into swing"]
    #[field(default = 1.0)]
    pub anchor_inertia_scale: f32,
}

#[doc = "SpringBone swing carried from tick to tick (runtime only, stepped by anim.spring_bone)"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(runtime_of = SpringBone)]
pub struct SpringBoneRuntime {
    pub simulation_sim_initialized: bool,
    pub simulation_reset_count: u32,
}

#[doc = "Water that does not run, with its surface at the entity's origin"]
#[derive(Clone, Debug, Reflect, Component)]
pub struct StillWater {
    #[doc = "Half the size of the surface along the entity's X and Z"]
    #[field(default = read("[5.0, 5.0]"))]
    pub half_extents_xz_m: Vec2,
    #[doc = "From the surface down to the bottom"]
    #[field(default = 2.0, at_least = 0.0)]
    pub depth_m: f32,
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

#[doc = "Subculture NPR/PBR hybrid character shading look of the scene (ramp LUT, SSS, rim, face, hair, eye, fabric, outline)."]
#[derive(Clone, Debug, Reflect, Component)]
#[component(root_only, requires(Environment))]
pub struct Toon {
    #[field(default = 0.5, range(0.0, 1.0))]
    pub ramp_default_shadow_threshold_ratio: f32,
    #[field(default = 0.045, range(0.0, 1.0))]
    pub ramp_default_shadow_softness_ratio: f32,
    #[field(default = 0.18, range(0.0, 1.0))]
    pub ramp_default_deep_shadow_threshold_ratio: f32,
    #[field(default = 0.1, range(0.0, 1.0))]
    pub ramp_default_deep_shadow_softness_ratio: f32,
    #[field(default = read("[0.6, 0.58, 0.72]"), linear_color)]
    pub ramp_default_shadow_tint: Vec3,
    #[field(default = read("[0.4, 0.38, 0.55]"), linear_color)]
    pub ramp_default_deep_shadow_tint: Vec3,
    #[field(default = 0.5, range(0.0, 1.0))]
    pub ramp_skin_shadow_threshold_ratio: f32,
    #[field(default = 0.035, range(0.0, 1.0))]
    pub ramp_skin_shadow_softness_ratio: f32,
    #[field(default = 0.14, range(0.0, 1.0))]
    pub ramp_skin_deep_shadow_threshold_ratio: f32,
    #[field(default = 0.1, range(0.0, 1.0))]
    pub ramp_skin_deep_shadow_softness_ratio: f32,
    #[field(default = read("[0.88, 0.66, 0.66]"), linear_color)]
    pub ramp_skin_shadow_tint: Vec3,
    #[field(default = read("[0.7, 0.5, 0.56]"), linear_color)]
    pub ramp_skin_deep_shadow_tint: Vec3,
    #[field(default = 0.48, range(0.0, 1.0))]
    pub ramp_hair_shadow_threshold_ratio: f32,
    #[field(default = 0.06, range(0.0, 1.0))]
    pub ramp_hair_shadow_softness_ratio: f32,
    #[field(default = 0.16, range(0.0, 1.0))]
    pub ramp_hair_deep_shadow_threshold_ratio: f32,
    #[field(default = 0.12, range(0.0, 1.0))]
    pub ramp_hair_deep_shadow_softness_ratio: f32,
    #[field(default = read("[0.62, 0.56, 0.7]"), linear_color)]
    pub ramp_hair_shadow_tint: Vec3,
    #[field(default = read("[0.42, 0.38, 0.54]"), linear_color)]
    pub ramp_hair_deep_shadow_tint: Vec3,
    #[field(default = 0.5, range(0.0, 1.0))]
    pub ramp_cloth_shadow_threshold_ratio: f32,
    #[field(default = 0.045, range(0.0, 1.0))]
    pub ramp_cloth_shadow_softness_ratio: f32,
    #[field(default = 0.18, range(0.0, 1.0))]
    pub ramp_cloth_deep_shadow_threshold_ratio: f32,
    #[field(default = 0.1, range(0.0, 1.0))]
    pub ramp_cloth_deep_shadow_softness_ratio: f32,
    #[field(default = read("[0.6, 0.58, 0.72]"), linear_color)]
    pub ramp_cloth_shadow_tint: Vec3,
    #[field(default = read("[0.4, 0.38, 0.55]"), linear_color)]
    pub ramp_cloth_deep_shadow_tint: Vec3,
    #[field(default = 0.48, range(0.0, 1.0))]
    pub ramp_metal_shadow_threshold_ratio: f32,
    #[field(default = 0.025, range(0.0, 1.0))]
    pub ramp_metal_shadow_softness_ratio: f32,
    #[field(default = 0.18, range(0.0, 1.0))]
    pub ramp_metal_deep_shadow_threshold_ratio: f32,
    #[field(default = 0.06, range(0.0, 1.0))]
    pub ramp_metal_deep_shadow_softness_ratio: f32,
    #[field(default = read("[0.56, 0.56, 0.68]"), linear_color)]
    pub ramp_metal_shadow_tint: Vec3,
    #[field(default = read("[0.36, 0.36, 0.5]"), linear_color)]
    pub ramp_metal_deep_shadow_tint: Vec3,
    #[field(default = 1.0, at_least = 0.0)]
    pub shading_direct_light_scale: f32,
    #[field(default = 1.0, at_least = 0.0)]
    pub shading_ambient_scale: f32,
    #[field(default = 0.75, advanced, range(0.0, 1.0))]
    pub shading_ibl_flatten_blend: f32,
    #[field(advanced, at_least = 0.0)]
    pub shading_min_shadow_light_ratio: f32,
    #[field(default = 1.0, advanced, at_least = 0.001)]
    pub shading_light_max_ratio: f32,
    #[field(default = 1.0, advanced, range(0.0, 1.0))]
    pub shading_rim_light_facing_blend: f32,
    #[field(default = 0.35, advanced, range(0.0, 1.0))]
    pub shading_indirect_camera_pull_blend: f32,
    #[field(default = 1.0, advanced, range(0.0, 1.0))]
    pub shading_indirect_head_spherical_blend: f32,
    #[field(default = 0.45, advanced, range(0.0, 1.0))]
    pub shading_indirect_max_saturation: f32,
    #[field(default = 0.6, advanced, range(0.0, 1.0))]
    pub shading_indirect_skin_saturation: f32,
    #[field(default = 0.6, advanced, range(0.0, 1.0))]
    pub shading_indirect_min_value_ratio: f32,
    #[field(default = 1.25, advanced, at_least = 1.0)]
    pub shading_indirect_max_value_ratio: f32,
    #[field(default = 0.35, range(0.0, 1.0))]
    pub shading_far_side_shadow_ratio: f32,
    #[field(default = read("[1.0, 0.42, 0.3]"), linear_color)]
    pub shading_sss_tint: Vec3,
    #[field(default = 0.22, at_least = 0.0)]
    pub shading_sss_strength: f32,
    #[field(default = read("[0.78, 0.84, 1.0]"), linear_color)]
    pub shading_shadow_cool_tint: Vec3,
    #[field(range(0.0, 1.0))]
    pub shading_shadow_cool_blend: f32,
    #[field(default = true)]
    pub shading_rim_enabled: bool,
    #[field(default = read("[1.0, 0.97, 0.92]"), linear_color)]
    pub shading_rim_color: Vec3,
    #[field(default = 0.55, at_least = 0.0)]
    pub shading_rim_strength: f32,
    #[field(default = 3.5, range(0.0, 64.0))]
    pub shading_rim_width_pixels: f32,
    #[field(default = 0.06, advanced, at_least = 0.001)]
    pub shading_rim_depth_threshold_m: f32,
    #[field(default = 0.35, advanced, range(0.0, 1.0))]
    pub shading_rim_shadow_side_scale: f32,
    #[field(default = 2.0, advanced, range(0.25, 16.0))]
    pub shading_rim_fresnel_exponent: f32,
    #[field(default = 0.12, advanced, range(0.0, 1.0))]
    pub shading_rim_dark_strength: f32,
    #[field(default = 0.8, advanced, range(0.0, 1.0))]
    pub shading_local_light_value_preserve_blend: f32,
    #[field(default = 0.04, advanced, range(0.0, 1.0))]
    pub shading_face_sdf_softness_ratio: f32,
    #[field(default = 0.8, advanced, range(0.0, 1.0))]
    pub shading_face_spherical_normal_blend: f32,
    #[field(default = 0.085, advanced)]
    pub shading_face_center_height_m: f32,
    #[field(default = 0.13, advanced, at_least = 0.001)]
    pub shading_face_radius_m: f32,
    #[field(default = 0.45, advanced, range(0.0, 1.0))]
    pub shading_face_nose_line_strength: f32,
    #[field(default = true)]
    pub shading_hair_shadow_enabled: bool,
    #[field(default = 7.0, advanced, range(0.0, 64.0))]
    pub shading_hair_shadow_offset_pixels: f32,
    #[field(default = 0.55, range(0.0, 1.0))]
    pub shading_hair_shadow_strength: f32,
    #[field(default = 0.12, advanced, at_least = 0.001)]
    pub shading_hair_shadow_max_depth_m: f32,
    #[field(default = 0.2, at_least = 0.0)]
    pub shading_hair_specular_strength: f32,
    #[field(default = 220.0, advanced, at_least = 1.0)]
    pub shading_hair_specular_exponent: f32,
    #[field(default = 0.12, advanced)]
    pub shading_hair_specular_shift_ratio: f32,
    #[field(default = 0.65, advanced, range(0.0, 1.0))]
    pub shading_hair_spherical_blend: f32,
    #[field(default = 0.06, advanced, at_least = 0.0)]
    pub shading_hair_secondary_strength: f32,
    #[field(default = 40.0, advanced, at_least = 1.0)]
    pub shading_hair_secondary_exponent: f32,
    #[field(default = -0.18, advanced)]
    pub shading_hair_secondary_shift_ratio: f32,
    #[field(default = 0.3, advanced, range(0.0, 1.0))]
    pub shading_hair_view_lock_blend: f32,
    #[field(default = 0.012, advanced, range(-0.25, 0.25))]
    pub shading_eye_parallax_depth_uv: f32,
    #[field(default = 1.4, at_least = 0.0)]
    pub shading_eye_highlight_strength: f32,
    #[field(default = 180.0, advanced, at_least = 1.0)]
    pub shading_eye_highlight_exponent: f32,
    #[field(default = 0.72, advanced, range(0.0, 1.0))]
    pub shading_eye_always_lit_ratio: f32,
    #[field(default = true)]
    pub shading_see_through_enabled: bool,
    #[field(default = 0.45, range(0.0, 1.0))]
    pub shading_see_through_brow_opacity: f32,
    #[field(default = 0.2, advanced, range(0.0, 1.0))]
    pub shading_see_through_eye_opacity: f32,
    #[field(default = 0.18, advanced, range(0.01, 2.0))]
    pub shading_see_through_max_depth_m: f32,
    #[field(default = 70.0, advanced, range(5.0, 90.0))]
    pub shading_see_through_horizontal_angle_deg: f32,
    #[field(default = 45.0, advanced, range(5.0, 90.0))]
    pub shading_see_through_vertical_angle_deg: f32,
    #[field(default = 0.85, at_least = 0.0)]
    pub shading_specular_strength: f32,
    #[field(default = 0.65, range(0.0, 1.0))]
    pub shading_mat_cap_strength: f32,
    #[field(default = 0.55, advanced, range(0.0, 1.0))]
    pub shading_mat_cap_shadow_scale: f32,
    #[field(default = 0.35, range(0.0, 2.0))]
    pub shading_fabric_sheen_strength: f32,
    #[field(default = 0.25, advanced, range(0.0, 1.0))]
    pub shading_fabric_rim_darkening_strength: f32,
    #[field(default = 0.5, advanced, range(0.0, 1.0))]
    pub shading_screen_ao_strength: f32,
    #[field(default = true)]
    pub shading_outline_enabled: bool,
    #[field(default = 1.6, range(0.0, 32.0))]
    pub shading_outline_width_pixels: f32,
    #[field(default = 0.004, advanced, at_least = 0.0)]
    pub shading_outline_max_width_m: f32,
    #[field(default = 14.0, advanced, at_least = 0.0)]
    pub shading_outline_fade_start_m: f32,
    #[field(default = 24.0, advanced, at_least = 0.01)]
    pub shading_outline_fade_length_m: f32,
    #[field(default = 0.0006, advanced, range(0.0, 0.05))]
    pub shading_outline_depth_bias_ndc: f32,
    #[field(default = 0.6, advanced, range(0.0, 1.0))]
    pub shading_outline_flatten_view_z_blend: f32,
    #[field(default = read("[0.28, 0.22, 0.26]"), linear_color)]
    pub shading_outline_dark_tint: Vec3,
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
    pub views: Vec<CameraView>,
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

#[doc = "What appears where a body drops into this water"]
#[derive(Clone, Debug, Reflect, Component)]
pub struct WaterSplash {
    #[doc = "Spawned at the surface; it must remove itself, as a ParticleEffect that plays once does"]
    pub prefab: PrefabPath,
    #[doc = "A body that falls slower than this makes waves only"]
    #[field(default = 1.0, at_least = 0.0)]
    pub min_drop_speed_mps: f32,
}

#[doc = "What flies up where this water breaks: rapids, waves on a beach"]
#[derive(Clone, Debug, Reflect, Component)]
pub struct WaterSpray {
    #[doc = "Particle effect that plays near the camera while water breaks; its forward is up and downstream"]
    pub effect: ParticleEffectPath,
}

#[doc = "The weather of the whole scene; one per scene. Clouds, sunlight, fog, rain, snow, wind and wet or snowy ground follow by themselves. Change Kind at any time, the weather turns over ChangeSec"]
#[derive(Clone, Debug, Reflect, Component)]
pub struct Weather {
    #[doc = "What the weather is, or is turning into"]
    #[field(default = read("\"Clear\""))]
    pub kind: choices::Kind,
    #[doc = "Seconds until a change of Kind is complete; snow and puddles take longer to come and go"]
    #[field(default = 20.0, at_least = 0.0)]
    pub change_sec: f32,
}

#[doc = "The weather at this moment, between two kinds or settled"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(runtime_of = Weather)]
pub struct WeatherRuntime {
    pub started: bool,
    #[field(default = read("\"Clear\""))]
    pub changing_to: choices::Kind,
    pub change_elapsed_sec: f32,
    #[field(default = read("{\"cloud_color\": [0.72, 0.98, 1.45], \"cloud_cover_ratio\": 0.0, \"cloud_transmittance_ratio\": 0.5, \"dust_density_per_m\": 0.0, \"fog_density_per_m\": 0.0, \"lightnings_per_sec\": 0.0, \"rain_per_hour_mm\": 0.0, \"snow_per_hour_mm\": 0.0, \"wind_speed_mps\": 0.0}"), keeps_unnamed_entries)]
    pub changed_from: WeatherConditions,
    #[field(default = read("{\"cloud_color\": [0.72, 0.98, 1.45], \"cloud_cover_ratio\": 0.0, \"cloud_transmittance_ratio\": 0.5, \"dust_density_per_m\": 0.0, \"fog_density_per_m\": 0.0, \"lightnings_per_sec\": 0.0, \"rain_per_hour_mm\": 0.0, \"snow_per_hour_mm\": 0.0, \"wind_speed_mps\": 0.0}"), keeps_unnamed_entries)]
    pub now: WeatherConditions,
    pub ground_wetness_ratio: f32,
    pub puddle_fill_ratio: f32,
    pub snow_cover_ratio: f32,
    pub rain_travel_m: Vec3,
    pub snow_travel_m: Vec3,
    pub air_travel_m: Vec3,
    pub rain_velocity_mps: Vec3,
    pub snow_velocity_mps: Vec3,
    pub wind_velocity_mps: Vec3,
    #[field(default = 1000000.0)]
    pub lightning_age_sec: f32,
    pub lightning_bearing_rad: f32,
    #[field(default = 1000.0)]
    pub lightning_distance_m: f32,
    pub lightning_seed: u32,
}

#[doc = "UI showcase: a thing on the bench and the parts it can get"]
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Transform))]
pub struct Workbench {
    pub scrap: u32,
    #[doc = "How long the key is held"]
    #[field(default = 1.0)]
    pub build_sec: f32,
    pub stats: Vec<BenchStat>,
    pub parts: Vec<BenchPart>,
}

#[doc = "What a first-person camera shows of the weapon its character has equipped; looks only, spawned under the camera from the weapon's first_person_model prefab."]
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
    #[field(default = read("\"00000000-0000-0000-0000-000000000000\""))]
    pub launcher: EntityRef,
    pub remaining_lifetime_sec: f32,
    pub shot_number: u32,
    #[field(default = read("\"00000000-0000-0000-0000-000000000000\""), read_only)]
    pub first_hit: EntityRef,
    #[field(read_only)]
    pub hit_position: WorldPosition,
    #[doc = "Away from what it hit"]
    #[field(read_only)]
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
    #[field(read_only)]
    pub shots_fired: u32,
    #[doc = "Eye position at the last shot"]
    #[field(read_only)]
    pub aim_position: WorldPosition,
    #[doc = "Direction of the last shot"]
    #[field(read_only)]
    pub aim_direction: Vec3,
    #[doc = "Shots the host has made a ball for; it catches up with ShotsFired"]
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
    #[field(default = read("{\"duration_sec\": 2.0, \"elapsed_sec\": 0.0, \"repeating\": false}"), keeps_unnamed_entries)]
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
pub struct ChaserStart {
}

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
pub struct ExitZone {
}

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
pub struct FallRespawnPending {
}

pub fn register(world: &mut World, module: &str) {
    match module {
        "showcase" => {
            world.register::<AgedUnit>();
            world.register::<AiController>();
            world.register::<AnimationCacheRuntime>();
            world.register::<AnimationClipPlayer>();
            world.register::<AnimationGraphPlayer>();
            world.register::<Animator>();
            world.register::<AnimatorRuntime>();
            world.register::<Bag>();
            world.register::<BagItem>();
            world.register::<Behavior>();
            world.register::<BehaviorRuntime>();
            world.register::<BenchCamera>();
            world.register::<BenchLight>();
            world.register::<BreakAway>();
            world.register::<CameraShake>();
            world.register::<CameraShakeRuntime>();
            world.register::<CameraShot>();
            world.register::<CharacterController>();
            world.register::<CharacterControllerRuntime>();
            world.register::<CharacterExternalControl>();
            world.register::<CharacterMoveInput>();
            world.register::<Collider>();
            world.register::<DespawnOnExit>();
            world.register::<Expire>();
            world.register::<Expression>();
            world.register::<FilmLoop>();
            world.register::<FirstPersonCamera>();
            world.register::<FirstPersonCameraRuntime>();
            world.register::<FixedAngleCamera>();
            world.register::<Fog>();
            world.register::<FootPlacementRuntime>();
            world.register::<GameStart>();
            world.register::<Grow>();
            world.register::<HandIk>();
            world.register::<Hero>();
            world.register::<HeroFace>();
            world.register::<HeroGear>();
            world.register::<HeroGreeting>();
            world.register::<Interactable>();
            world.register::<InteractableRuntime>();
            world.register::<Interactor>();
            world.register::<InteractorAffordances>();
            world.register::<InteractorRuntime>();
            world.register::<KinematicMover>();
            world.register::<KinematicMoverRuntime>();
            world.register::<LeaderPose>();
            world.register::<LevelVariants>();
            world.register::<LightPulse>();
            world.register::<LockedAxes>();
            world.register::<LocomotionInputRuntime>();
            world.register::<LookAtIk>();
            world.register::<NavigationAgent>();
            world.register::<NavigationAgentRuntime>();
            world.register::<NavigationObstacle>();
            world.register::<NavigationSurface>();
            world.register::<Perceivable>();
            world.register::<Perception>();
            world.register::<PerceptionRuntime>();
            world.register::<Player>();
            world.register::<PlayerRuntime>();
            world.register::<PlayerStart>();
            world.register::<PostProcess>();
            world.register::<PostProcessVolume>();
            world.register::<Ragdoll>();
            world.register::<RagdollRuntime>();
            world.register::<Report>();
            world.register::<RigidBody>();
            world.register::<RigidBodyRuntime>();
            world.register::<River>();
            world.register::<RiverRuntime>();
            world.register::<Roster>();
            world.register::<RosterCamera>();
            world.register::<Saved>();
            world.register::<ScanTarget>();
            world.register::<ScanView>();
            world.register::<ScheduleBoard>();
            world.register::<ScheduledEvent>();
            world.register::<Sea>();
            world.register::<SeaRuntime>();
            world.register::<SeaShore>();
            world.register::<SeaShoreRuntime>();
            world.register::<Sensor>();
            world.register::<SensorRuntime>();
            world.register::<SettingsForm>();
            world.register::<SkinnedMesh>();
            world.register::<SkinnedMeshRuntime>();
            world.register::<SkyAtmosphere>();
            world.register::<SpawnAfter>();
            world.register::<SpellBolt>();
            world.register::<SpellCaster>();
            world.register::<SpringBone>();
            world.register::<SpringBoneRuntime>();
            world.register::<StillWater>();
            world.register::<Storage>();
            world.register::<StoredItem>();
            world.register::<Sway>();
            world.register::<ThirdPersonCamera>();
            world.register::<ThirdPersonCameraRuntime>();
            world.register::<Toon>();
            world.register::<UiPage>();
            world.register::<ViewCamera>();
            world.register::<WaterSplash>();
            world.register::<WaterSpray>();
            world.register::<Weather>();
            world.register::<WeatherRuntime>();
            world.register::<Workbench>();
        }
        "first_person_sample" => {
            world.register::<AiController>();
            world.register::<AnimationCacheRuntime>();
            world.register::<AnimationClipPlayer>();
            world.register::<AnimationGraphPlayer>();
            world.register::<Animator>();
            world.register::<AnimatorRuntime>();
            world.register::<Behavior>();
            world.register::<BehaviorRuntime>();
            world.register::<CameraShake>();
            world.register::<CameraShakeRuntime>();
            world.register::<CharacterController>();
            world.register::<CharacterControllerRuntime>();
            world.register::<CharacterExternalControl>();
            world.register::<CharacterMoveInput>();
            world.register::<Collider>();
            world.register::<DespawnOnExit>();
            world.register::<Expression>();
            world.register::<FirstPersonCamera>();
            world.register::<FirstPersonCameraRuntime>();
            world.register::<FirstPersonModel>();
            world.register::<FixedAngleCamera>();
            world.register::<Fog>();
            world.register::<FootPlacementRuntime>();
            world.register::<GameStart>();
            world.register::<HandIk>();
            world.register::<Interactable>();
            world.register::<InteractableRuntime>();
            world.register::<Interactor>();
            world.register::<InteractorAffordances>();
            world.register::<InteractorRuntime>();
            world.register::<KinematicMover>();
            world.register::<KinematicMoverRuntime>();
            world.register::<LeaderPose>();
            world.register::<LockedAxes>();
            world.register::<LocomotionInputRuntime>();
            world.register::<LookAtIk>();
            world.register::<NavigationAgent>();
            world.register::<NavigationAgentRuntime>();
            world.register::<NavigationObstacle>();
            world.register::<NavigationSurface>();
            world.register::<Perceivable>();
            world.register::<Perception>();
            world.register::<PerceptionRuntime>();
            world.register::<Player>();
            world.register::<PlayerRuntime>();
            world.register::<PlayerStart>();
            world.register::<PostProcess>();
            world.register::<PostProcessVolume>();
            world.register::<Projectile>();
            world.register::<ProjectileLauncher>();
            world.register::<Ragdoll>();
            world.register::<RagdollRuntime>();
            world.register::<RigidBody>();
            world.register::<RigidBodyRuntime>();
            world.register::<River>();
            world.register::<RiverRuntime>();
            world.register::<Saved>();
            world.register::<Sea>();
            world.register::<SeaRuntime>();
            world.register::<SeaShore>();
            world.register::<SeaShoreRuntime>();
            world.register::<Sensor>();
            world.register::<SensorRuntime>();
            world.register::<SkinnedMesh>();
            world.register::<SkinnedMeshRuntime>();
            world.register::<SkyAtmosphere>();
            world.register::<SpringBone>();
            world.register::<SpringBoneRuntime>();
            world.register::<StillWater>();
            world.register::<ThirdPersonCamera>();
            world.register::<ThirdPersonCameraRuntime>();
            world.register::<Toon>();
            world.register::<WaterSplash>();
            world.register::<WaterSpray>();
            world.register::<WeaponHolder>();
            world.register::<Weather>();
            world.register::<WeatherRuntime>();
        }
        "horror_sample" => {
            world.register::<AiController>();
            world.register::<AnimationCacheRuntime>();
            world.register::<AnimationClipPlayer>();
            world.register::<AnimationGraphPlayer>();
            world.register::<Animator>();
            world.register::<AnimatorRuntime>();
            world.register::<Behavior>();
            world.register::<BehaviorRuntime>();
            world.register::<CameraShake>();
            world.register::<CameraShakeRuntime>();
            world.register::<CharacterController>();
            world.register::<CharacterControllerRuntime>();
            world.register::<CharacterExternalControl>();
            world.register::<CharacterMoveInput>();
            world.register::<Chaser>();
            world.register::<ChaserPatrolPoint>();
            world.register::<ChaserStart>();
            world.register::<Collider>();
            world.register::<DespawnOnExit>();
            world.register::<Door>();
            world.register::<Drawer>();
            world.register::<ExitZone>();
            world.register::<Expression>();
            world.register::<FirstPersonCamera>();
            world.register::<FirstPersonCameraRuntime>();
            world.register::<FixedAngleCamera>();
            world.register::<Fog>();
            world.register::<FootPlacementRuntime>();
            world.register::<GameStart>();
            world.register::<HandIk>();
            world.register::<HidingSpot>();
            world.register::<Interactable>();
            world.register::<InteractableRuntime>();
            world.register::<Interactor>();
            world.register::<InteractorAffordances>();
            world.register::<InteractorRuntime>();
            world.register::<KeyPickup>();
            world.register::<KeyRing>();
            world.register::<KinematicMover>();
            world.register::<KinematicMoverRuntime>();
            world.register::<LeaderPose>();
            world.register::<LockedAxes>();
            world.register::<LocomotionInputRuntime>();
            world.register::<LookAtIk>();
            world.register::<Memo>();
            world.register::<MemoLog>();
            world.register::<NavigationAgent>();
            world.register::<NavigationAgentRuntime>();
            world.register::<NavigationObstacle>();
            world.register::<NavigationSurface>();
            world.register::<Perceivable>();
            world.register::<Perception>();
            world.register::<PerceptionRuntime>();
            world.register::<Player>();
            world.register::<PlayerRuntime>();
            world.register::<PlayerStart>();
            world.register::<PostProcess>();
            world.register::<PostProcessVolume>();
            world.register::<Ragdoll>();
            world.register::<RagdollRuntime>();
            world.register::<RigidBody>();
            world.register::<RigidBodyRuntime>();
            world.register::<River>();
            world.register::<RiverRuntime>();
            world.register::<RunningNoise>();
            world.register::<Saved>();
            world.register::<Sea>();
            world.register::<SeaRuntime>();
            world.register::<SeaShore>();
            world.register::<SeaShoreRuntime>();
            world.register::<Sensor>();
            world.register::<SensorRuntime>();
            world.register::<SkinnedMesh>();
            world.register::<SkinnedMeshRuntime>();
            world.register::<SkyAtmosphere>();
            world.register::<SpringBone>();
            world.register::<SpringBoneRuntime>();
            world.register::<StillWater>();
            world.register::<ThirdPersonCamera>();
            world.register::<ThirdPersonCameraRuntime>();
            world.register::<Toon>();
            world.register::<WaterSplash>();
            world.register::<WaterSpray>();
            world.register::<Weather>();
            world.register::<WeatherRuntime>();
        }
        "third_person_sample" => {
            world.register::<AiController>();
            world.register::<AnimationCacheRuntime>();
            world.register::<AnimationClipPlayer>();
            world.register::<AnimationGraphPlayer>();
            world.register::<Animator>();
            world.register::<AnimatorRuntime>();
            world.register::<Behavior>();
            world.register::<BehaviorRuntime>();
            world.register::<CameraShake>();
            world.register::<CameraShakeRuntime>();
            world.register::<CharacterController>();
            world.register::<CharacterControllerRuntime>();
            world.register::<CharacterExternalControl>();
            world.register::<CharacterMoveInput>();
            world.register::<Collider>();
            world.register::<DespawnOnExit>();
            world.register::<Expression>();
            world.register::<FallRespawn>();
            world.register::<FallRespawnPending>();
            world.register::<FirstPersonCamera>();
            world.register::<FirstPersonCameraRuntime>();
            world.register::<FixedAngleCamera>();
            world.register::<Fog>();
            world.register::<FootPlacementRuntime>();
            world.register::<GameStart>();
            world.register::<HandIk>();
            world.register::<Interactable>();
            world.register::<InteractableRuntime>();
            world.register::<Interactor>();
            world.register::<InteractorAffordances>();
            world.register::<InteractorRuntime>();
            world.register::<KinematicMover>();
            world.register::<KinematicMoverRuntime>();
            world.register::<LeaderPose>();
            world.register::<LockedAxes>();
            world.register::<LocomotionInputRuntime>();
            world.register::<LookAtIk>();
            world.register::<NavigationAgent>();
            world.register::<NavigationAgentRuntime>();
            world.register::<NavigationObstacle>();
            world.register::<NavigationSurface>();
            world.register::<Perceivable>();
            world.register::<Perception>();
            world.register::<PerceptionRuntime>();
            world.register::<Player>();
            world.register::<PlayerRuntime>();
            world.register::<PlayerStart>();
            world.register::<PostProcess>();
            world.register::<PostProcessVolume>();
            world.register::<Ragdoll>();
            world.register::<RagdollRuntime>();
            world.register::<RigidBody>();
            world.register::<RigidBodyRuntime>();
            world.register::<River>();
            world.register::<RiverRuntime>();
            world.register::<Saved>();
            world.register::<Sea>();
            world.register::<SeaRuntime>();
            world.register::<SeaShore>();
            world.register::<SeaShoreRuntime>();
            world.register::<Sensor>();
            world.register::<SensorRuntime>();
            world.register::<SkinnedMesh>();
            world.register::<SkinnedMeshRuntime>();
            world.register::<SkyAtmosphere>();
            world.register::<SpringBone>();
            world.register::<SpringBoneRuntime>();
            world.register::<StillWater>();
            world.register::<ThirdPersonCamera>();
            world.register::<ThirdPersonCameraRuntime>();
            world.register::<Toon>();
            world.register::<WaterSplash>();
            world.register::<WaterSpray>();
            world.register::<Weather>();
            world.register::<WeatherRuntime>();
        }
        _ => {}
    }
}
