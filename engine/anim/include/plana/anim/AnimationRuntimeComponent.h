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
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"

namespace plana::anim {

// Carried animation state of one SkeletalMesh entity: everything the next anim.step reads back to produce its
// result (state machine, crossfade source pose, root-motion bookkeeping, SpringBone swing). Runtime only: never
// saved to scenes, kept across scene hot reloads, shown by Inspect. AnimationSystem adds it to every
// SkeletalMesh entity; its private per-entity table keeps only rebuildable caches (asset leases, joint indices,
// skinning matrices, the SpringBone rig), so that table can be dropped at any time without changing the result.
struct AnimationRuntimeComponent {
    // Locomotion / graph state machine.
    bool StateInitialized = false;
    LocomotionAnimationState ActiveState = LocomotionAnimationState::Grounded;
    std::string ActiveCustomStateName;
    f32 StateTransitionElapsed = 1.0f;
    f32 StateLocalTimeSec = 0.0f;
    // Index in the state's MovingClips playing since the state started, or -1 for its normal clip.
    i32 StateMovingClip = -1;
    std::string ActiveUpperBodyAction;

    // Last evaluated local pose (the crossfade source and, while ragdoll-driven, the held pose), and the pose
    // frozen when the active state last changed.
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
    // Foot locks, lean spring and velocity history of the locomotion adjustments (LocomotionAdjustment.h).
    LocomotionAdjustmentState Locomotion;
    // Motion matching playback of the Grounded state (MotionMatching.h), when the graph profile enables it.
    MotionMatchingState MotionMatching;
    // Eased weights of the 2D blend space's clips, and the first of the two lags they follow (AnimationGraphProfile
    // BlendWeightHalfLifeSec). Empty until the first Grounded pose.
    std::vector<f32> BlendWeights;
    std::vector<f32> BlendWeightsLeading;
    // Captured turn playing over the blend space (TurnAround.h).
    TurnAroundState TurnAround;
    bool RagdollDriven = false;
    // Model-space joint matrices of the last evaluation (after IK and SpringBone). Read back on the next tick by
    // runtime systems (foot IK probes, ragdoll activation, camera targets) before anim.step runs again.
    std::vector<core::Mat4> ModelSpaceMatrices;

    // Root motion: previous sample time of the active clip and the delta waiting for the physics hand-off.
    bool HasPreviousRootSample = false;
    f32 PreviousRootSampleTime = 0.0f;
    RootMotionDelta PendingRootMotion{};

    // Simulated time skipped by distance-based update throttling, applied on the next evaluated tick.
    f32 AccumulatedThrottleSec = 0.0f;

    SpringBoneSimState SpringSim;

    [[nodiscard]] const std::vector<JointLocalTransform>& TransitionSourcePose() const noexcept {
        return BasePoses.empty() ? LocalPoses : BasePoses;
    }

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

}  // namespace plana::anim
