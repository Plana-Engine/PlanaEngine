use std::sync::{Arc, Weak};

use plana_asset::animation::AnimationClip;
use plana_asset::asset_manager::AssetManager;
use plana_asset::humanoid::Avatar;
use plana_asset::skeleton::Skeleton;
use plana_core::asset_path::{AnimationClipPath, AvatarPath, MeshPath, SkeletonPath};
use plana_core::math::{Mat4, Vec2, Vec3};
use plana_core::string_id::StringId;
use plana_world::components::AnimationKey;
use plana_world::entity::EntityRef;
use plana_world::skinning::SkinningPalette;
use plana_world::{Component, Reflect, Resource};

use crate::clips::{ClipSlot, FollowedAsset};
use crate::components::{AnimationGraphPlayer, Animator, Posture, SkinnedMesh, SpringBone};
use crate::graph::AnimationGraph;
use crate::humanoid_joints::HumanoidJoints;
use crate::inertialization::Inertialization;
use crate::locomotion_adjustment::LocomotionAdjustmentState;
use crate::mmd_rig_solver::{
    MmdSolveStats, find_appends_above_humanoid_bones, find_appends_after_adjustments,
};
use crate::motion::{MotionMatchingState, TrajectoryState};
use crate::pose::JointTransform;
use crate::retarget::RetargetRig;
use crate::spring_bone::SpringBoneSim;
use crate::spring_bone_rig::SpringBoneRig;
use crate::turn_around::TurnAroundState;

/// How the clip moves this tick.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct RootMotionDelta {
    /// None leaves the entity to its controller.
    pub entity_step: Option<RootStep>,
    /// The turn of a motion matching clip, whether or not it moves the character.
    pub clip_turn_yaw_delta_rad: Option<f32>,
}

/// How far the clip moves the entity, in the entity's own space.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct RootStep {
    pub translation_m: Vec3,
    pub yaw_rad: f32,
}

impl RootMotionDelta {
    pub(crate) fn add_move(&mut self, translation_m: Vec3, yaw_rad: f32) {
        let step = self.entity_step.get_or_insert_default();
        step.translation_m += translation_m;
        step.yaw_rad += yaw_rad;
    }
}

/// A morph target of a mesh, by its name or by its index. No mesh means every mesh of the entity.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct MorphWeight {
    pub mesh_path: String,
    pub name: String,
    pub index: Option<u32>,
    pub weight: f32,
}

/// What the played clips tell the adjustments about the pose.
#[derive(Clone, Copy, Debug, Default)]
pub struct LocomotionPoseOutput {
    pub clip_speed_mps: f32,
    pub clip_direction: Vec2,
    pub uses_clip_contacts: bool,
    /// Left, right.
    pub clip_contacts: [bool; 2],
    pub pose_jump_count: u32,
}

/// The landing clip that plays over the walk after a jump.
#[derive(Clone, Copy, Debug)]
pub struct Landing {
    pub time_sec: f32,
    /// Never later than the end of the clip.
    pub end_sec: f32,
    pub state: StringId,
    pub moving_clip: Option<usize>,
}

/// Carried animation state (runtime only): state machine, transition pose, root motion
#[derive(Clone, Debug, Reflect, Component)]
#[component(key = AnimationKey, runtime_of = SkinnedMesh)]
pub struct AnimatorRuntime {
    pub full_body_montage: Option<StringId>,
    #[field(skip)]
    pub full_body_montage_restarts: bool,
    // Asked for in the air (an air kick, a hit in a jump); the jump pose does not end it.
    #[field(skip)]
    pub full_body_montage_in_air: bool,
    pub target_state: Posture,
    pub target_custom_state_name: Option<StringId>,
    pub upper_body_montage: Option<StringId>,
    pub target_upper_body_layer: Option<StringId>,
    pub target_upper_body_weight: f32,

    pub current_time_sec: f32,
    pub normalized_phase: f32,
    pub clock_started: bool,
    /// The clip of the clip player that `current_time_sec` belongs to.
    pub clock_clip_path: Option<AnimationClipPath>,
    pub upper_body_time_sec: f32,
    pub blink_timer_sec: f32,

    pub external_drive_applied: bool,
    pub external_clip_path: Option<AnimationClipPath>,
    pub external_time_sec: f32,

    pub state_initialized: bool,
    pub active_state: Posture,
    pub active_custom_state_name: Option<StringId>,
    pub state_local_time_sec: f32,
    #[field(skip)]
    pub state_moving_clip: Option<usize>,
    #[field(skip)]
    pub landing: Option<Landing>,
    pub active_upper_body_layer: Option<StringId>,

    // The pose of the clips alone. The adjustments start from it, so that they never add up.
    #[field(skip)]
    pub base_poses: Vec<JointTransform>,
    #[field(skip)]
    pub previous_base_poses: Vec<JointTransform>,
    pub since_previous_base_pose_sec: f32,
    #[field(skip)]
    pub inertialization: Inertialization,
    pub pending_inertialization: bool,
    /// How far into the clip of the air the character is.
    pub shown_air_fraction: Option<f32>,
    #[field(skip)]
    pub pose_output: LocomotionPoseOutput,
    #[field(skip)]
    pub locomotion: LocomotionAdjustmentState,
    #[field(skip)]
    pub trajectory: TrajectoryState,
    #[field(skip)]
    pub motion_matching: MotionMatchingState,
    #[field(skip)]
    pub blend_weights: Vec<f32>,
    #[field(skip)]
    pub blend_weights_leading: Vec<f32>,
    #[field(skip)]
    pub turn_around: TurnAroundState,
    pub ragdoll_driven: bool,
    // Of the entity's Transform at the last evaluation.
    pub teleport_serial: u32,

    #[field(skip)]
    pub pending_root_motion: RootMotionDelta,

    pub only_seen_small: bool,
    pub since_last_pose_sec: f32,
}

impl AnimatorRuntime {
    /// What the character is to do: a montage goes first, then the state of its graph player.
    pub fn aim_at_state(
        &mut self,
        animator: &Animator,
        graph_player: Option<&AnimationGraphPlayer>,
        posture: Posture,
    ) {
        let on_ground = matches!(posture, Posture::Grounded | Posture::CustomState);
        self.full_body_montage_in_air &= posture == Posture::Jumping;
        let plays_air_montage = self.full_body_montage_in_air && self.full_body_montage.is_some();
        let asked_state = graph_player.and_then(|player| player.custom_state_name);
        (self.target_state, self.target_custom_state_name) = if !on_ground && !plays_air_montage {
            self.full_body_montage = None;
            self.full_body_montage_restarts = false;
            (posture, None)
        } else {
            match self.full_body_montage.or(asked_state) {
                Some(state) => (Posture::CustomState, Some(state)),
                None => (Posture::Grounded, None),
            }
        };
        (self.target_upper_body_layer, self.target_upper_body_weight) =
            if self.upper_body_montage.is_none() {
                (animator.upper_body_layer, animator.upper_body_weight)
            } else {
                (self.upper_body_montage, 1.0)
            };
    }

    pub fn starting_at(animator: Option<&Animator>) -> Self {
        Self {
            current_time_sec: animator.map_or(0.0, |animator| animator.start_time_sec),
            clock_started: true,
            ..Self::default()
        }
    }

    /// Forgets the motion of the character on its feet: a ragdoll moves it another way.
    pub fn reset_grounded_motion(&mut self) {
        self.pending_inertialization = false;
        self.inertialization.active = false;
        self.locomotion = LocomotionAdjustmentState::default();
        self.trajectory = TrajectoryState::default();
        self.motion_matching = MotionMatchingState::default();
    }

    pub fn fits_joints(&self, joint_count: usize) -> bool {
        self.base_poses.is_empty() || self.base_poses.len() == joint_count
    }
    /// Forgets what the character showed on another skeleton; its clock and its state go on.
    pub fn forget_poses(&mut self) {
        self.reset_grounded_motion();
        self.base_poses.clear();
        self.previous_base_poses.clear();
        self.turn_around = TurnAroundState::default();
        self.ragdoll_driven = false;
    }

    /// A level has many characters that were near once, and each rewind keyframe has a copy of what they hold.
    pub fn free_poses(&mut self) {
        self.base_poses = Vec::new();
        self.previous_base_poses = Vec::new();
        self.inertialization = Inertialization::default();
    }

    pub fn active_state_key(&self) -> StringId {
        self.active_state.state_key(self.active_custom_state_name)
    }
    pub fn target_state_key(&self) -> StringId {
        self.target_state.state_key(self.target_custom_state_name)
    }
}

/// What the animation shows this tick (runtime only): skinning matrices, morph weights, avatar
#[derive(Clone, Debug, Reflect, Component)]
#[component(key = AnimationKey, runtime_of = SkinnedMesh)]
pub struct SkinnedMeshRuntime {
    pub shows_leader_pose: bool,
    // So small on screen that its fine motion cannot be seen.
    pub looks_small: bool,
    #[field(skip)]
    pub avatar: Option<Arc<Avatar>>,
    #[field(skip)]
    pub local_poses: Vec<JointTransform>,
    #[field(skip)]
    pub model_matrices: Vec<Mat4>,
    #[field(skip)]
    pub skinning_matrices: SkinningPalette,
    #[field(skip)]
    pub morph_weights: Vec<MorphWeight>,
    #[field(skip)]
    pub previous_morph_weights: Vec<MorphWeight>,
}

impl SkinnedMeshRuntime {
    /// Until the next pose is made, there is none.
    pub fn free_poses(&mut self) {
        *self = Self {
            shows_leader_pose: self.shows_leader_pose,
            looks_small: self.looks_small,
            avatar: self.avatar.take(),
            ..Self::default()
        };
    }
}

/// SpringBone swing carried from tick to tick (runtime only, stepped by anim.evaluate)
#[derive(Clone, Debug, Reflect, Component)]
#[component(key = AnimationKey, runtime_of = SpringBone)]
pub struct SpringBoneRuntime {
    #[field(skip)]
    pub simulation: SpringBoneSim,
}

/// The yaw of the hips where a clip with root motion starts.
#[derive(Clone, Debug)]
pub struct RootYawBase {
    pub clip: Weak<AnimationClip>,
    pub retarget_rig: Option<Weak<RetargetRig>>,
    pub yaw_rad: f32,
}

/// The skeleton of the entity and what follows from it.
#[derive(Clone, Debug)]
pub struct BoundSkeleton {
    pub skeleton: Arc<Skeleton>,
    pub avatar: Option<Arc<Avatar>>,
    pub avatar_path: String,
    pub joints: HumanoidJoints,
    /// Longest side of the box around the bind pose's joints.
    pub size_m: f32,
    pub appends_above_humanoid_bones: Vec<u32>,
    pub appends_after_adjustments: Vec<u32>,
}

impl BoundSkeleton {
    pub fn new(skeleton: Arc<Skeleton>, avatar_path: &str, avatar: Option<Arc<Avatar>>) -> Self {
        let bind = skeleton.bind_model_matrices();
        let positions = || bind.iter().map(|matrix| matrix.w_axis.truncate());
        let low = positions().fold(Vec3::splat(f32::MAX), Vec3::min);
        let high = positions().fold(Vec3::splat(f32::MIN), Vec3::max);
        let Vec3 { x, y, z } = high - low;
        Self {
            joints: HumanoidJoints::new(&skeleton, avatar.as_deref()),
            size_m: x.max(y).max(z),
            appends_above_humanoid_bones: avatar.as_deref().map_or_else(Vec::new, |avatar| {
                find_appends_above_humanoid_bones(&skeleton, avatar)
            }),
            appends_after_adjustments: find_appends_after_adjustments(&skeleton, avatar.as_deref()),
            skeleton,
            avatar,
            avatar_path: avatar_path.to_owned(),
        }
    }
}

/// A graph on a skeleton. The clips of a graph stay loaded for as long as an entity holds this.
#[derive(Debug)]
pub struct GraphUse {
    pub graph: Arc<AnimationGraph>,
    pub bound: Arc<BoundSkeleton>,
}

impl GraphUse {
    pub fn is_for(&self, graph: &Arc<AnimationGraph>, bound: &BoundSkeleton) -> bool {
        Arc::ptr_eq(&self.graph, graph)
            && Arc::ptr_eq(&self.bound.skeleton, &bound.skeleton)
            && match (&self.bound.avatar, &bound.avatar) {
                (Some(own), Some(other)) => Arc::ptr_eq(own, other),
                (None, None) => true,
                _ => false,
            }
    }
}

#[derive(Clone, Debug)]
pub struct BoundSpringRig {
    pub rig: SpringBoneRig,
    pub bound: Arc<BoundSkeleton>,
    pub max_joints: u32,
}

/// What the animation keeps for one entity between ticks (runtime only): loaded clips, joint indices, rigs
#[derive(Clone, Debug, Reflect, Component)]
#[component(key = AnimationKey, runtime_of = SkinnedMesh)]
pub struct AnimationCacheRuntime {
    #[field(skip)]
    pub last_active_clip_path: String,
    #[field(skip)]
    pub last_landing_clip_path: String,
    #[field(skip)]
    pub last_blend_weights: Vec<f32>,

    #[field(skip)]
    pub root_yaw_base: Option<RootYawBase>,

    #[field(skip)]
    pub skeleton: FollowedAsset<Skeleton>,
    #[field(skip)]
    pub bound: Option<Arc<BoundSkeleton>>,

    #[field(skip)]
    pub leader: Option<EntityRef>,
    #[field(skip)]
    pub player_clip: ClipSlot,
    #[field(skip)]
    pub clip_outside_graph: ClipSlot,
    #[field(skip)]
    pub upper_body_clip: ClipSlot,
    #[field(skip)]
    pub graph_use: Option<Arc<GraphUse>>,

    #[field(skip)]
    pub reported_broken_pose: bool,
    #[field(skip)]
    pub clip_morphs: Vec<MorphWeight>,

    #[field(skip)]
    pub spring_rig: Option<BoundSpringRig>,
    #[field(skip)]
    pub mmd_stats: MmdSolveStats,
}

/// What the animation of the whole World carries to the next tick.
#[derive(Clone, Debug, Reflect, Resource)]
#[resource(key = AnimationKey)]
pub struct AnimationWorldState {
    /// Stands while the simulation is paused.
    pub sim_time_sec: f64,
    pub steps_executed: u64,
    /// The assets the entity caches were made from.
    pub asset_manifest_revision: u64,
}

#[derive(Clone, Debug)]
pub struct CharacterModel {
    pub mesh: MeshPath,
    pub skeleton: SkeletonPath,
    pub avatar: AvatarPath,
}

/// Every cooked humanoid model in the order of its path, also after an import.
#[derive(Clone, Debug, Default, Resource)]
#[resource(key = AnimationKey)]
pub struct CharacterModels {
    pub models: Vec<CharacterModel>,
    asset_manifest_revision: u64,
}

impl CharacterModels {
    pub(crate) fn update(&mut self, assets: &AssetManager, manifest_revision: u64) {
        if self.asset_manifest_revision == manifest_revision {
            return;
        }
        self.asset_manifest_revision = manifest_revision;
        let models = assets.humanoid_models();
        let models = models.iter().filter_map(|model| {
            Some(CharacterModel {
                mesh: MeshPath::from_text(&model.logical_path),
                skeleton: SkeletonPath::from_text(model.skeleton_path.as_ref()?),
                avatar: AvatarPath::from_text(model.avatar_path.as_ref()?),
            })
        });
        self.models = models.collect();
    }
}
