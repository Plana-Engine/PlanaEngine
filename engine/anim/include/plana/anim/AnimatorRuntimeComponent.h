#pragma once

#include <string>
#include <vector>

#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationTypes.h"
#include "plana/anim/Inertialization.h"
#include "plana/anim/LocomotionAdjustment.h"
#include "plana/anim/MotionMatching.h"
#include "plana/anim/TurnAround.h"
#include "plana/core/AssetPath.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"

namespace plana::anim {

// Defined in engine/anim/src only: World gives a writable AnimatorRuntimeComponent to the caller passing one.
struct AnimationWriteKey;

// Carried animation state of one SkinnedMesh entity: everything the next tick's animation systems read back to produce
// its result (state machine, transition source pose, root-motion bookkeeping). Runtime only: never
// saved to scenes, kept across scene hot reloads, shown by Inspect. AnimationEngine adds it to every
// SkinnedMesh entity; its private per-entity table keeps only rebuildable caches (asset leases, joint indices,
// skinning matrices), so that table can be dropped at any time without changing the result.
struct AnimatorRuntimeComponent {
    // Only anim changes this component (AGENTS.md rule `write-owner`); other modules send it requests.
    using WriteKey = AnimationWriteKey;
    using RuntimeOf = SkinnedMeshComponent;

    // The one-shot action playing (AnimationActionRequest), empty when none, and whether a request asked to start it
    // again from the beginning.
    std::string ActionStateName;
    bool ActionRestart = false;
    // The state anim.state plays this tick, resolved from the posture (LocomotionInputRuntimeComponent),
    // ActionStateName and the Animator's CustomStateName (TargetCustomStateName is set only for CustomState).
    LocomotionAnimationState TargetState = LocomotionAnimationState::Grounded;
    std::string TargetCustomStateName;
    // The one-shot upper-body layer playing (AnimationUpperBodyActionRequest), empty when none, and the upper-body
    // layer anim.pose plays this tick: the one-shot, else the Animator's UpperBodyAction.
    std::string UpperBodyActionName;
    f32 UpperBodyActionWeight = 0.0f;
    std::string TargetUpperBodyAction;
    f32 TargetUpperBodyWeight = 0.0f;

    // Playback clocks anim.state advances: the clip time (clip player and state clips), the locomotion cycle phase
    // [0..1] and the upper-body layer time.
    f32 CurrentTimeSec = 0.0f;
    f32 NormalizedPhase = 0.0f;
    // Whether the clip clock started at the Animator's StartTimeSec (MakeAnimatorRuntime): anim.prepare starts it on
    // the first tick after the component appears with its SkinnedMesh.
    bool ClockStarted = false;
    f32 UpperBodyTimeSec = 0.0f;

    // Auto-blink phase of the ExpressionComponent (seconds into the blink interval).
    f32 BlinkTimerSec = 0.0f;

    // Timeline drive (AnimationExternalDriveRequest): whether the last advancing tick played one, and its clip
    // and time. Frames without a tick (zero-dt refreshes, offscreen captures) keep playing it while Applied is set, so
    // the pose never drops to the Animator's clip between ticks.
    bool ExternalDriveApplied = false;
    core::AnimationClipPath ExternalClipPath;
    f32 ExternalTimeSec = 0.0f;

    // Locomotion / graph state machine.
    bool StateInitialized = false;
    LocomotionAnimationState ActiveState = LocomotionAnimationState::Grounded;
    std::string ActiveCustomStateName;
    f32 StateLocalTimeSec = 0.0f;
    // Index in the state's MovingClips playing since the state started, or -1 for its normal clip.
    i32 StateMovingClip = -1;
    // Landing clip playing since touchdown: its time, and which (-1 = the standing one, else MovingLandClips index);
    // LandingTimeSec < 0 = none. LandingStateKey: the state it belongs to (GraphStateKey).
    f32 LandingTimeSec = -1.0f;
    std::string LandingStateKey;
    i32 LandingMovingClip = -1;
    std::string ActiveUpperBodyAction;

    // The pose frozen when the active state last changed (the start of the transition).
    std::vector<JointLocalTransform> FrozenTransitionPose;
    // SkinnedMeshRuntimeComponent::LocalPoses before the upper body layer, lean and IK of that tick. Transitions start
    // from it: those adjustments are applied again on top, and would otherwise count twice. Empty = the shown
    // LocalPoses (a ragdoll drives the pose).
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
    // Eased weights of the 2D blend space's clips, and the first of the two lags they follow (AnimationGraph
    // BlendWeightHalfLifeSec). Empty until the first Grounded pose.
    std::vector<f32> BlendWeights;
    std::vector<f32> BlendWeightsLeading;
    // Captured turn playing over the blend space (TurnAround.h).
    TurnAroundState TurnAround;
    bool RagdollDriven = false;

    // Root motion of the last tick's pose, read by character.root_motion_handoff before physics; anim.prepare starts it
    // again from zero on every tick that moves (a paused tick or a frame without one keeps it).
    RootMotionDelta PendingRootMotion{};

    // Simulated time skipped by distance-based update throttling, applied on the next evaluated tick.
    f32 AccumulatedThrottleSec = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The state anim.state plays for this posture, action and Animator: a posture other than Grounded wins (and ends the
// action), then the action, then the graph player's CustomStateName, then the locomotion blend space. The upper-body
// layer likewise: the one-shot, then the Animator's UpperBodyAction.
void ResolveTargetState(
    const AnimatorComponent& Animator,
    const AnimationGraphPlayerComponent* GraphPlayer,
    LocomotionAnimationState Posture,
    AnimatorRuntimeComponent& Run
);

// The carried state an entity starts with: its clip clock at the Animator's StartTimeSec (0 without an Animator).
[[nodiscard]] inline AnimatorRuntimeComponent MakeAnimatorRuntime(const AnimatorComponent* Animator) {
    AnimatorRuntimeComponent Run{};
    if (Animator != nullptr) {
        Run.CurrentTimeSec = Animator->StartTimeSec;
    }
    Run.ClockStarted = true;
    return Run;
}

}  // namespace plana::anim
