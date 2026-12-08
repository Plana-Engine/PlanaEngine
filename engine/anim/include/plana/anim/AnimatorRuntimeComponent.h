#pragma once

#include <string>
#include <vector>

#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationTypes.h"
#include "plana/anim/Inertialization.h"
#include "plana/anim/LocomotionAdjustment.h"
#include "plana/anim/MotionMatching.h"
#include "plana/anim/SpringBoneSolver.h"
#include "plana/anim/TurnAround.h"
#include "plana/core/GroundMotion.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"

namespace plana::anim {

// Defined in engine/anim/src only: World gives a writable AnimatorRuntimeComponent to the caller passing one.
struct AnimationWriteKey;

// Carried animation state of one SkeletalMesh entity: everything the next tick's animation systems read back to produce
// its result (state machine, transition source pose, root-motion bookkeeping, SpringBone swing). Runtime only: never
// saved to scenes, kept across scene hot reloads, shown by Inspect. AnimationEngine adds it to every
// SkeletalMesh entity; its private per-entity table keeps only rebuildable caches (asset leases, joint indices,
// skinning matrices, the SpringBone rig), so that table can be dropped at any time without changing the result.
struct AnimatorRuntimeComponent {
    // Only anim changes this component (AGENTS.md rule `write-owner`); other modules send it requests.
    using WriteKey = AnimationWriteKey;
    using RuntimeOf = SkeletalMeshComponent;

    // Posture the character's physics puts it in (written by runtime.humanoid_post_physics from its CharacterController
    // or Ragdoll; Grounded without either): Grounded, Jumping, Ragdoll, GetUpFront or GetUpBack.
    LocomotionAnimationState LocomotionState = LocomotionAnimationState::Grounded;
    // The one-shot action playing (AnimationActionRequest), empty when none, and whether a request asked to start it
    // again from the beginning.
    std::string ActionStateName;
    bool ActionRestart = false;
    // The state anim.state plays this tick, resolved from LocomotionState, ActionStateName and the Animator's
    // CustomStateName (TargetCustomStateName is set only for CustomState).
    LocomotionAnimationState TargetState = LocomotionAnimationState::Grounded;
    std::string TargetCustomStateName;
    // The one-shot upper-body layer playing (AnimationUpperBodyActionRequest), empty when none, and the upper-body
    // layer anim.pose plays this tick: the one-shot, else the Animator's UpperBodyAction.
    std::string UpperBodyActionName;
    f32 UpperBodyActionWeight = 0.0f;
    std::string TargetUpperBodyAction;
    f32 TargetUpperBodyWeight = 0.0f;

    // Playback clocks anim.state advances: the clip time (SingleClip and state clips), the locomotion cycle phase
    // [0..1] and the upper-body layer time.
    f32 CurrentTimeSec = 0.0f;
    f32 NormalizedPhase = 0.0f;
    f32 UpperBodyTimeSec = 0.0f;

    // The character's movement this tick, copied from its CharacterController by runtime.humanoid_post_physics:
    // planar speed, character-local velocity [x, z] driving the 2D blend space (core::Axis: forward -Z, right +X),
    // the direction it is asked to go (length 0 = no input, up to 1) and the ground rules its mover follows (zero
    // when nothing moves it by them; motion matching steps them forward to predict the path).
    f32 LocomotionSpeedMps = 0.0f;
    core::Vec2 LocalMoveVelocityMps{0.0f, 0.0f};
    core::Vec2 LocalMoveInput{0.0f, 0.0f};
    core::GroundMoveLimits LocalMoveLimits{};
    // The character's mover crouches (AnimationMovementRequest::Crouching), for CrouchPoseComponent.
    bool Crouching = false;
    // Auto-blink phase of the ExpressionComponent (seconds into the blink interval).
    f32 BlinkTimerSec = 0.0f;

    // Timeline drive (AnimationExternalDriveRequest): whether the last advancing tick played one, and its clip
    // and time. Frames without a tick (zero-dt refreshes, offscreen captures) keep playing it while Applied is set, so
    // the pose never drops to the Animator's clip between ticks.
    bool ExternalDriveApplied = false;
    std::string ExternalClipPath;
    f32 ExternalTimeSec = 0.0f;

    // Locomotion / graph state machine.
    bool StateInitialized = false;
    LocomotionAnimationState ActiveState = LocomotionAnimationState::Grounded;
    std::string ActiveCustomStateName;
    f32 StateLocalTimeSec = 0.0f;
    // Index in the state's MovingClips playing since the state started, or -1 for its normal clip.
    i32 StateMovingClip = -1;
    std::string ActiveUpperBodyAction;

    // Last evaluated local pose (while ragdoll-driven, the held pose), and the pose frozen when the active state last
    // changed (the start of the transition).
    std::vector<JointLocalTransform> LocalPoses;
    std::vector<JointLocalTransform> FrozenTransitionPose;
    // LocalPoses before the upper body layer, lean and IK of that tick. Transitions start from it: those adjustments
    // are applied again on top, and would otherwise count twice. Empty = LocalPoses (a ragdoll drives the pose).
    std::vector<JointLocalTransform> BasePoses;
    // The base pose one advancing tick before the last one (the velocity of a transition's source pose), the
    // offsets an Inertialization transition is still fading out, and whether a transition waits for its
    // destination pose (taken on the tick the state changed, after the new state is sampled).
    std::vector<JointLocalTransform> PreviousLocalPoses;
    PoseInertializationState Inertialization;
    bool PendingInertialization = false;
    // What the pose stage hands the locomotion adjustments this tick, and their foot locks, lean spring and velocity
    // history (LocomotionAdjustment.h).
    LocomotionPoseOutput PoseOutput;
    LocomotionAdjustmentState Locomotion;
    // Predicted path (anim.trajectory) and motion matching playback (anim.motion_matching, played by anim.pose) of the
    // Grounded state, when the graph profile enables motion matching (MotionMatching.h).
    LocomotionTrajectoryState Trajectory;
    MotionMatchingState MotionMatching;
    // Eased weights of the 2D blend space's clips, and the first of the two lags they follow (AnimationGraphProfile
    // BlendWeightHalfLifeSec). Empty until the first Grounded pose.
    std::vector<f32> BlendWeights;
    std::vector<f32> BlendWeightsLeading;
    // Captured turn playing over the blend space (TurnAround.h).
    TurnAroundState TurnAround;
    bool RagdollDriven = false;
    // Model-space joint matrices of the last evaluation (after IK and SpringBone). Read back on the next tick by
    // runtime systems (foot IK probes, ragdoll activation, camera targets) before the animation systems run again.
    std::vector<core::Mat4> ModelSpaceMatrices;

    // Root motion delta waiting for the physics hand-off.
    RootMotionDelta PendingRootMotion{};

    // Simulated time skipped by distance-based update throttling, applied on the next evaluated tick.
    f32 AccumulatedThrottleSec = 0.0f;

    SpringBoneSimState SpringSim;

    [[nodiscard]] const std::vector<JointLocalTransform>& TransitionSourcePose() const noexcept {
        return BasePoses.empty() ? LocalPoses : BasePoses;
    }

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The state anim.state plays for this posture, action and Animator: a posture other than Grounded wins (and ends the
// action), then the action, then the Animator's CustomStateName, then the locomotion blend space. The upper-body layer
// likewise: the one-shot, then the Animator's UpperBodyAction.
void ResolveTargetState(const AnimatorComponent& Animator, AnimatorRuntimeComponent& Run);

// The carried state an entity starts with: its clip clock at the Animator's StartTimeSec (0 without an Animator).
[[nodiscard]] inline AnimatorRuntimeComponent MakeAnimatorRuntime(const AnimatorComponent* Animator) {
    AnimatorRuntimeComponent Run{};
    if (Animator != nullptr) {
        Run.CurrentTimeSec = Animator->StartTimeSec;
    }
    return Run;
}

}  // namespace plana::anim
