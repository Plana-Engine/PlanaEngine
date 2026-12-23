#pragma once

#include <span>
#include <vector>

#include "plana/anim/AnimationTypes.h"
#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::anim {

[[nodiscard]] f32 HalfLifeToDamping(f32 HalfLifeSec) noexcept;

void DecaySpring(core::Vec3& Offset, core::Vec3& Velocity, f32 HalfLifeSec, f32 DeltaSec) noexcept;

void DecaySpring(f32& Offset, f32& Velocity, f32 HalfLifeSec, f32 DeltaSec) noexcept;

void DampSpring(f32& Value, f32& Velocity, f32 Goal, f32 HalfLifeSec, f32 DeltaSec) noexcept;
void DampSpring(
    core::Vec2& Value,
    core::Vec2& Velocity,
    const core::Vec2& Goal,
    f32 HalfLifeSec,
    f32 DeltaSec
) noexcept;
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
