#pragma once

#include <span>
#include <vector>

#include "plana/anim/AnimationTypes.h"
#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::anim {

// Critically damped springs and pose inertialization (offset blending). At a transition the new pose plays at
// once; the difference to the pose that was on screen (and its velocity) is kept as a per-joint offset that decays
// to zero, so nothing pops and no second pose is evaluated while the offset fades. Method: D. Bollo, "Inertialization:
// High-Performance Animation Transitions in Gears of War" (GDC 2018), in the spring form of D. Holden,
// "Spring-It-On" (theorangeduck.com). Pure functions: the same inputs always give the same result.

[[nodiscard]] f32 HalfLifeToDamping(f32 HalfLifeSec) noexcept;

void DecaySpring(core::Vec3& Offset, core::Vec3& Velocity, f32 HalfLifeSec, f32 DeltaSec) noexcept;

void DampSpring(
    core::Vec3& Value,
    core::Vec3& Velocity,
    const core::Vec3& Goal,
    f32 HalfLifeSec,
    f32 DeltaSec
) noexcept;

[[nodiscard]] core::Vec3 QuatToScaledAngleAxis(const core::Quat& Rotation) noexcept;
[[nodiscard]] core::Quat ScaledAngleAxisToQuat(const core::Vec3& ScaledAxis) noexcept;

struct PoseInertializationState {
    bool Active = false;
    std::vector<core::Vec3> RotationOffsets;
    std::vector<core::Vec3> RotationVelocities;
    std::vector<core::Vec3> TranslationOffsets;
    std::vector<core::Vec3> TranslationVelocities;
};

void BeginPoseInertialization(
    std::span<const JointLocalTransform> CurrentPose,
    std::span<const JointLocalTransform> PreviousPose,
    std::span<const JointLocalTransform> DestinationPose,
    f32 DeltaSec,
    PoseInertializationState& State,
    std::span<const JointLocalTransform> DestinationPreviousPose = {}
);

void StepPoseInertialization(PoseInertializationState& State, f32 HalfLifeSec, f32 DeltaSec);
void StepPoseInertialization(
    PoseInertializationState& State,
    std::span<const f32> JointHalfLifeSec,
    f32 HalfLifeSec,
    f32 DeltaSec
);

void ApplyPoseInertialization(const PoseInertializationState& State, std::span<JointLocalTransform> InOutPose);

}  // namespace plana::anim
