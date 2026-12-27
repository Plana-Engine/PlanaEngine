//! Turns clips into the pose of a character and corrects that pose for the ground it stands on.

pub mod arm_clearance;
pub mod clip_channels;
pub mod clips;
pub mod cloth;
pub mod cloth_rig;
pub mod components;
pub mod engine;
pub mod evaluation;
pub mod foot_placement;
pub mod graph;
pub mod humanoid_joints;
pub mod inertialization;
mod inspect;
pub mod locomotion_adjustment;
pub mod locomotion_pose;
pub mod mmd_rig_solver;
pub mod motion;
mod motion_matching_pose;
pub mod pose;
pub mod pose_adjustment;
pub mod pose_evaluation;
mod ragdoll;
pub mod retarget;
pub mod runtime;
pub mod sampling;
pub mod scratch;
pub mod shown_pose;
mod sockets;
pub mod spring_bone;
pub mod spring_bone_rig;
pub mod turn_around;
mod turn_around_pose;
pub mod two_bone_ik;

use plana_world::components::ANIMATION_WRITE;
use plana_world::scheduler::Scheduler;
use plana_world::system::{SystemStage, WhilePaused};
use plana_world::world::{TuningOwner, World};

pub fn register_types(world: &mut World) {
    world.register::<components::SkinnedMesh>();
    world.register::<components::LeaderPose>();
    world.register::<components::Animator>();
    world.register::<components::AnimationClipPlayer>();
    world.register::<components::AnimationGraphPlayer>();
    world.register::<components::FootPlacementRuntime>();
    world.register::<components::LocomotionInputRuntime>();
    world.register::<components::LookAtIk>();
    world.register::<components::HandIk>();
    world.register::<components::Expression>();
    world.register::<components::SpringBone>();
    world.register::<runtime::AnimatorRuntime>();
    world.register::<runtime::SkinnedMeshRuntime>();
    world.register::<runtime::SpringBoneRuntime>();
    world.register::<runtime::AnimationCacheRuntime>();
    world.set_resource(runtime::AnimationWorldState::default());
    world.set_resource(runtime::CharacterModels::default());
    world.register_tuning::<spring_bone::SpringBoneTuning>(TuningOwner::Engine);
    world.register_request::<components::AnimationActionRequest>();
    world.register_request::<components::AnimationUpperBodyActionRequest>();
    world.register_request::<components::AnimationExternalDriveRequest>();
    world.register_request::<components::AnimationRagdollPoseRequest>();
    world.register_message::<components::AnimationNotifyMessage>();
}

/// The world also needs an [`engine::AnimationEngine`] as a service.
pub fn add_systems(systems: &mut Scheduler) {
    systems
        .add_with(
            &ANIMATION_WRITE,
            SystemStage::Physics,
            ragdoll::apply_ragdoll_poses,
        )
        .named("anim.ragdoll_pose");
    systems
        .add_with(
            &ANIMATION_WRITE,
            SystemStage::Animation,
            engine::evaluate_characters,
        )
        .named("anim.evaluate")
        .in_pause(WhilePaused::RunsInAnyPause);
    systems
        .add_with(
            &ANIMATION_WRITE,
            SystemStage::Animation,
            sockets::place_sockets,
        )
        .named("anim.finish")
        .after("anim.evaluate")
        .before("world.sync_animated_transforms")
        .in_pause(WhilePaused::RunsInAnyPause);
}
