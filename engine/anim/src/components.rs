use plana_core::angle::{Degrees, Radians};
use plana_core::asset_path::{AnimationClipPath, AnimationGraphPath, AvatarPath, SkeletonPath};
use plana_core::ground_motion::GroundMoveLimits;
use plana_core::math::{DVec3, Quat, Vec2, Vec3, WorldPosition};
use plana_core::string_id::StringId;
use plana_world::components::{GameplayKey, Mesh};
use plana_world::entity::EntityRef;
use plana_world::world::{Message, Request, SharedBy};
use plana_world::{Component, NamedEnum, Reflect};

/// What a character does as a whole.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash, NamedEnum)]
pub enum Posture {
    #[default]
    Grounded,
    Jumping,
    CustomState,
    Ragdoll,
    GetUpFront,
    GetUpBack,
}

impl Posture {
    /// The state of a graph that shows this posture.
    pub fn state_key(self, custom_state: Option<StringId>) -> StringId {
        custom_state
            .filter(|_| self == Self::CustomState)
            .unwrap_or_else(|| StringId::new(self.name()))
    }
}

/// Skinning of the entity's Mesh (a skinned model): skeleton and humanoid avatar
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Mesh))]
pub struct SkinnedMesh {
    /// Logical cooked skeleton path
    pub skeleton_asset_path: Option<SkeletonPath>,
    /// Optional .avatar.json path (auto-resolved from skeleton if empty)
    pub avatar_asset_path: Option<AvatarPath>,
}

/// The SkinnedMesh shows the pose of Leader (an outfit part following the body), sharing its bone palette
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(SkinnedMesh))]
pub struct LeaderPose {
    /// Entity (Uuid) whose pose and bone palette this one shows (zero copy; skeletons must match)
    pub leader: EntityRef,
}

/// Playback speed, clock, state transitions, upper-body layer and root motion of the entity's clip or graph player
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(SkinnedMesh), root_only)]
pub struct Animator {
    /// Animation playback rate multiplier
    #[field(default = 1.0)]
    pub playback_speed_scale: f32,
    /// Clip time the entity starts at (its animation clock begins here)
    pub start_time_sec: f32,
    /// State change: seconds for the offset to the old pose to halve (0 = cut)
    #[field(default = 0.05)]
    pub transition_half_life_sec: f32,
    /// Upper-body masked/additive layer: a clip path, or an upper body layer of the graph player's graph
    pub upper_body_layer: Option<StringId>,
    /// Upper-body layer blend weight [0..1]
    pub upper_body_weight: f32,
    /// Advance animation time on fixed ticks
    #[field(default = true)]
    pub playing: bool,
}

/// The Animator plays one clip (posed characters, timelines)
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(SkinnedMesh, Animator))]
pub struct AnimationClipPlayer {
    /// Clip the Animator plays
    pub clip_asset_path: Option<AnimationClipPath>,
    /// Wrap clip playback at duration boundary
    #[field(default = true)]
    pub looping: bool,
    /// The clip moves and turns the entity (graph players: extract_root_motion of the state)
    pub extract_root_motion: bool,
}

/// The Animator plays an animation graph (locomotion blend space or motion matching, states, montages)
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(SkinnedMesh, Animator), conflicts_with(AnimationClipPlayer))]
pub struct AnimationGraphPlayer {
    /// Animation graph file (*.animgraph.json), e.g. engine://animation_graphs/humanoid_blend_space.animgraph.json
    pub graph: Option<AnimationGraphPath>,
    /// Graph state kept while grounded (empty = locomotion blend space); montages, jumps and ragdoll play over it
    pub custom_state_name: Option<StringId>,
    /// Clip played for custom_state_name when the graph has no state of that name
    pub override_clip_path: Option<AnimationClipPath>,
}

/// The ground under the feet of a character that an animation graph moves
#[derive(Clone, Debug, Reflect, Component)]
#[component(key = GameplayKey, runtime_of = AnimationGraphPlayer)]
pub struct FootPlacementRuntime {
    /// foot IK targets are valid this tick
    pub active: bool,
    /// 2-bone foot IK blend weight [0..1]
    pub weight: f32,
    /// vertical pelvis offset in meters for stair/slope foot reach
    pub pelvis_height_offset_m: f32,
    /// ground under the left foot in character model space
    pub left_foot_ground_model_m: Vec3,
    /// ground under the right foot in character model space
    pub right_foot_ground_model_m: Vec3,
    /// raycast left foot ground normal in model space
    #[field(default = Vec3::Y)]
    pub left_foot_model_normal: Vec3,
    /// raycast right foot ground normal in model space
    #[field(default = Vec3::Y)]
    pub right_foot_model_normal: Vec3,
}

/// Posture and movement the character's physics leaves it in, for its animation (runtime only)
#[derive(Clone, Debug, Reflect, Component)]
#[component(key = GameplayKey, runtime_of = Animator)]
pub struct LocomotionInputRuntime {
    /// Posture
    pub posture: Posture,
    /// The feet stand on the ground
    #[field(default = true)]
    pub on_ground: bool,
    /// Ground speed
    pub locomotion_speed_mps: f32,
    /// Local ground velocity: x right, y = local z (forward is -y)
    pub local_move_velocity_xz_mps: Vec2,
    /// Local move input
    pub local_move_input: Vec2,
    /// Speed that the move input asks for, 0 in front of a wall
    pub asked_speed_mps: f32,
    /// How far the mover can still go before a wall that it stops at
    pub wall_ahead_m: Option<f32>,
    /// Turn left to the asked facing; empty when the mover faces its move
    pub local_facing_yaw_rad: Option<Radians>,
    #[field(skip)]
    pub local_move_limits: GroundMoveLimits,
    // How far moving ground, a lift or a platform, has carried the entity so far.
    #[field(skip)]
    pub ground_travel_m: DVec3,
    /// The mover crouches
    pub crouching: bool,
    /// The mover left the ground without a jump, or is past the top of one
    pub falling: bool,
    /// Time until a jump leaves the ground
    pub takeoff_sec: f32,
    /// Speed up, or down when negative
    pub vertical_speed_mps: f32,
}

/// Head / neck / chest look-at IK toward a world point
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(SkinnedMesh, Animator))]
pub struct LookAtIk {
    /// The point to look at
    #[field(default = WorldPosition::new(0.0, 1.6, -5.0))]
    pub target_world_position: WorldPosition,
    /// Look-at IK blend weight [0..1]; 0 turns it off
    pub weight: f32,
    /// Maximum horizontal head look-at cone angle (deg)
    #[field(default = Degrees(75.0))]
    pub max_yaw_deg: Degrees,
    /// Maximum vertical head look-at cone angle (deg)
    #[field(default = Degrees(50.0))]
    pub max_pitch_deg: Degrees,
}

/// Two-bone left / right hand IK toward model-space targets
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(SkinnedMesh, Animator))]
pub struct HandIk {
    /// Left hand 2-bone IK target in model space
    #[field(default = Vec3::new(-0.18, 1.02, -0.42), transient)]
    pub left_target_model_m: Vec3,
    /// Right hand 2-bone IK target in model space
    #[field(default = Vec3::new(0.18, 1.02, -0.42), transient)]
    pub right_target_model_m: Vec3,
    /// Left elbow pole-vector hint direction in model space
    #[field(default = Vec3::new(-0.45, -0.80, 0.38))]
    pub left_pole_model_direction: Vec3,
    /// Right elbow pole-vector hint direction in model space
    #[field(default = Vec3::new(0.45, -0.80, 0.38))]
    pub right_pole_model_direction: Vec3,
    /// Hand 2-bone IK blend weight [0..1]; 0 turns it off
    pub weight: f32,
}

/// VRM / Humanoid facial morph target preset weights & auto-blink
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(SkinnedMesh))]
pub struct Expression {
    /// Happy / Smile expression weight [0..1]
    pub happy_weight: f32,
    /// Angry expression weight [0..1]
    pub angry_weight: f32,
    /// Sad expression weight [0..1]
    pub sad_weight: f32,
    /// Relaxed expression weight [0..1]
    pub relaxed_weight: f32,
    /// Surprised expression weight [0..1]
    pub surprised_weight: f32,
    /// Manual eye blink weight [0..1]
    pub blink_weight: f32,
    /// Vowel 'Aa' mouth opening weight [0..1]
    pub aa_weight: f32,
    /// Vowel 'Ih' lip-sync weight [0..1]
    pub ih_weight: f32,
    /// Vowel 'Ou' lip-sync weight [0..1]
    pub ou_weight: f32,
    /// Vowel 'Ee' lip-sync weight [0..1]
    pub ee_weight: f32,
    /// Vowel 'Oh' lip-sync weight [0..1]
    pub oh_weight: f32,
    /// Size of the pupil: small when startled, large when moved
    #[field(default = 1.0, range(0.5, 1.5))]
    pub pupil_scale: f32,
    /// Brightness of the light mirrored in the eye: 0 = lifeless eyes
    #[field(default = 1.0, range(0.0, 1.0))]
    pub eye_catchlight_strength: f32,
    /// How much the light in the eye trembles, as if tears were welling up
    #[field(range(0.0, 1.0))]
    pub eye_tremble_strength: f32,
    /// Enable deterministic periodic eye blinking
    #[field(default = true)]
    pub auto_blink_enabled: bool,
    /// Time between automatic blinks, in seconds
    #[field(default = 3.8, at_least = 0.4)]
    pub blink_interval_sec: f32,
    /// Duration of a single blink pulse (seconds)
    #[field(default = 0.14)]
    pub blink_duration_sec: f32,
}

/// Optional VRM SpringBone secondary physics (hair / cloth / accessories) multipliers
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(SkinnedMesh))]
pub struct SpringBone {
    /// Simulate the cooked avatar spring bone chains for this entity
    #[field(default = true)]
    pub enabled: bool,
    /// Multiplier on the global springbone wind field force
    #[field(default = 1.0)]
    pub wind_scale: f32,
    /// Push of the air on the front of the character, for one that runs on the spot; 0.4 is a run
    pub headwind_strength: f32,
    /// Multiplier on per-joint stiffness toward the animated rest direction
    #[field(default = 1.0)]
    pub stiffness_scale: f32,
    /// Multiplier on per-joint gravity power
    #[field(default = 1.0)]
    pub gravity_scale: f32,
    /// Multiplier on per-joint drag force
    #[field(default = 1.0)]
    pub drag_scale: f32,
    /// Multiplier on the share of a chain anchor's (head / hips) motion that turns into swing
    #[field(default = 1.0)]
    pub anchor_inertia_scale: f32,
}

/// The part of the body that a montage moves. Each slot plays one montage at a time, and both can play at once.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash, NamedEnum)]
pub enum MontageSlot {
    /// In place of the walk, on an entity with an AnimationGraphPlayer
    #[default]
    FullBody,
    /// Over what the legs do, and over the upper_body_layer of the Animator
    UpperBody,
}

/// Plays a clip or an entry of the animation graph once on Target (a roll, an attack, a hit reaction). The entry says
/// how it plays: whether it loops, moves the entity or goes on to another. There is no montage asset. In a multiplayer
/// game the machine that steers the target decides: every other one ignores the request and shows what that one plays
#[derive(Clone, Debug, Reflect)]
pub struct AnimationMontageRequest {
    /// Entity with an Animator
    pub target: EntityRef,
    /// A state of the graph for the slot FullBody, an upper body layer of it for UpperBody, or a clip path for both;
    /// empty ends what the slot plays
    pub montage: Option<StringId>,
    /// The part of the body that it moves
    pub slot: MontageSlot,
}
impl Request for AnimationMontageRequest {}

/// Tells the other machines which montage starts or ends on a character that this one steers
#[derive(Clone, Debug, Reflect)]
pub struct AnimationMontageMessage {
    #[field(replicated)]
    pub target: EntityRef,
    #[field(replicated)]
    pub montage: Option<StringId>,
    #[field(replicated)]
    pub slot: MontageSlot,
}
impl Message for AnimationMontageMessage {
    const SHARED_BY: SharedBy<Self> = SharedBy::OwnerOf(|montage| montage.target);
}

impl AnimationMontageRequest {
    /// Plays a clip that the graph does not name. It does not move the entity.
    pub fn clip(target: EntityRef, clip: &AnimationClipPath, slot: MontageSlot) -> Self {
        Self {
            target,
            montage: Some(StringId::new(clip.as_str())),
            slot,
        }
    }
}

/// Plays the clip at its time on the target for this tick instead of its Animator (an external clock)
#[derive(Clone, Debug, Reflect)]
pub struct AnimationExternalDriveRequest {
    /// Driven entity
    pub target: EntityRef,
    /// Clip asset path
    pub clip_path: AnimationClipPath,
    /// Clip time
    pub time_sec: f32,
    /// The time jumped (a seek)
    pub cut: bool,
}
impl Request for AnimationExternalDriveRequest {}

/// Limb world poses of an active ragdoll after this tick's physics step
#[derive(Clone, Debug, Reflect)]
pub struct AnimationRagdollPoseRequest {
    /// Entity with a Ragdoll
    pub target: EntityRef,
    #[field(skip)]
    pub limbs: Vec<RagdollLimbPose>,
}
impl Request for AnimationRagdollPoseRequest {}

/// In the world.
#[derive(Clone, Copy, Debug, Default)]
pub struct RagdollLimbPose {
    pub joint: u32,
    pub position: WorldPosition,
    pub rotation: Quat,
}

/// A clip notify that fired this tick
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct AnimationNotifyMessage {
    /// Animated entity
    pub source: EntityRef,
    /// Notify name
    pub event_name: StringId,
    /// Locomotion phase [0..1] when it fired
    pub normalized_phase: f32,
    /// Planar speed when it fired
    pub locomotion_speed_mps: f32,
}
impl Message for AnimationNotifyMessage {}
