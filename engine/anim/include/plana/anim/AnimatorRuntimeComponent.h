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
#include "plana/core/StringId.h"
#include "plana/core/Types.h"

namespace plana::anim {

struct AnimationWriteKey;

struct AnimatorRuntimeComponent {
    using WriteKey = AnimationWriteKey;
    using RuntimeOf = SkinnedMeshComponent;

    core::StringId ActionStateName;
    bool ActionRestart = false;
    // Asked for in the air (an air kick, a hit in a jump); the jump pose does not end it.
    bool ActionInAir = false;
    LocomotionAnimationState TargetState = LocomotionAnimationState::Grounded;
    core::StringId TargetCustomStateName;
    core::StringId UpperBodyActionName;
    f32 UpperBodyActionWeight = 0.0f;
    core::StringId TargetUpperBodyAction;
    f32 TargetUpperBodyWeight = 0.0f;

    f32 CurrentTimeSec = 0.0f;
    f32 NormalizedPhase = 0.0f;
    bool ClockStarted = false;
    f32 UpperBodyTimeSec = 0.0f;

    f32 BlinkTimerSec = 0.0f;

    bool ExternalDriveApplied = false;
    core::AnimationClipPath ExternalClipPath;
    f32 ExternalTimeSec = 0.0f;

    bool StateInitialized = false;
    LocomotionAnimationState ActiveState = LocomotionAnimationState::Grounded;
    core::StringId ActiveCustomStateName;
    f32 StateLocalTimeSec = 0.0f;
    i32 StateMovingClip = -1;
    f32 LandingTimeSec = -1.0f;
    core::StringId LandingStateKey;
    i32 LandingMovingClip = -1;
    core::StringId ActiveUpperBodyAction;

    std::vector<JointLocalTransform> FrozenTransitionPose;
    std::vector<JointLocalTransform> BasePoses;
    std::vector<JointLocalTransform> PreviousLocalPoses;
    PoseInertializationState Inertialization;
    bool PendingInertialization = false;
    LocomotionPoseOutput PoseOutput;
    LocomotionAdjustmentState Locomotion;
    LocomotionTrajectoryState Trajectory;
    MotionMatchingState MotionMatching;
    std::vector<f32> BlendWeights;
    std::vector<f32> BlendWeightsLeading;
    TurnAroundState TurnAround;
    bool RagdollDriven = false;
    u32 TeleportSerial = 0;  // of the entity's Transform at the last evaluation

    RootMotionDelta PendingRootMotion{};

    bool OnlySeenSmall = false;
    f32 AccumulatedThrottleSec = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

void ResolveTargetState(
    const AnimatorComponent& Animator,
    const AnimationGraphPlayerComponent* GraphPlayer,
    LocomotionAnimationState Posture,
    AnimatorRuntimeComponent& Run
);

[[nodiscard]] inline AnimatorRuntimeComponent MakeAnimatorRuntime(const AnimatorComponent* Animator) {
    AnimatorRuntimeComponent Run{};
    if (Animator != nullptr) {
        Run.CurrentTimeSec = Animator->StartTimeSec;
    }
    Run.ClockStarted = true;
    return Run;
}

}  // namespace plana::anim
