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

// Damping of a critically damped spring that halves its distance to the goal every HalfLifeSec.
[[nodiscard]] f32 HalfLifeToDamping(f32 HalfLifeSec) noexcept;

// Moves Offset toward zero with a critically damped spring (exact, stable for any DeltaSec).
void DecaySpring(core::Vec3& Offset, core::Vec3& Velocity, f32 HalfLifeSec, f32 DeltaSec) noexcept;

// Moves Value toward Goal with a critically damped spring (exact, stable for any DeltaSec).
void DampSpring(
    core::Vec3& Value,
    core::Vec3& Velocity,
    const core::Vec3& Goal,
    f32 HalfLifeSec,
    f32 DeltaSec
) noexcept;

// Rotation as axis * angle (radians), the shortest way round; ScaledAngleAxisToQuat is its inverse.
[[nodiscard]] core::Vec3 QuatToScaledAngleAxis(const core::Quat& Rotation) noexcept;
[[nodiscard]] core::Quat ScaledAngleAxisToQuat(const core::Vec3& ScaledAxis) noexcept;

// Per-joint offsets still fading out. Runtime state of one entity (AnimationRuntimeComponent).
struct PoseInertializationState {
    bool Active = false;
    std::vector<core::Vec3> RotationOffsets;
    std::vector<core::Vec3> RotationVelocities;
    std::vector<core::Vec3> TranslationOffsets;
    std::vector<core::Vec3> TranslationVelocities;
};

// Starts a transition from the pose last shown (CurrentPose, with PreviousPose one DeltaSec earlier for its
// velocity; pass an empty PreviousPose for no velocity) to DestinationPose. The destination is treated as
// starting at rest. An offset still fading from an earlier transition is folded in, because CurrentPose already
// shows it.
void BeginPoseInertialization(
    std::span<const JointLocalTransform> CurrentPose,
    std::span<const JointLocalTransform> PreviousPose,
    std::span<const JointLocalTransform> DestinationPose,
    f32 DeltaSec,
    PoseInertializationState& State
);

// Decays every offset by DeltaSec; turns the state off once every offset and velocity is negligible.
void StepPoseInertialization(PoseInertializationState& State, f32 HalfLifeSec, f32 DeltaSec);

// Adds the remaining offsets to InOutPose (no-op when inactive or sized for another skeleton).
void ApplyPoseInertialization(const PoseInertializationState& State, std::span<JointLocalTransform> InOutPose);

}  // namespace plana::anim
