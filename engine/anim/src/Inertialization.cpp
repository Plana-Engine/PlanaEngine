#include "plana/anim/Inertialization.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace plana::anim {

namespace {

constexpr f32 SettledRotationRad = 1e-3f;
constexpr f32 SettledTranslationM = 1e-4f;
constexpr f32 SettledRotationVelocityRad = 1e-2f;
constexpr f32 SettledTranslationVelocityMps = 1e-3f;

core::Quat ShortestWay(const core::Quat& Rotation) noexcept {
    return (Rotation.w < 0.0f) ? -Rotation : Rotation;
}

template <typename ValueType>
void DecaySpringOf(ValueType& Offset, ValueType& Velocity, f32 HalfLifeSec, f32 DeltaSec) noexcept {
    if (!(DeltaSec > 0.0f)) {
        return;
    }
    const f32 HalfDamping = HalfLifeToDamping(HalfLifeSec) * 0.5f;
    const ValueType J1 = Velocity + Offset * HalfDamping;
    const f32 Decay = std::exp(-HalfDamping * DeltaSec);
    Offset = Decay * (Offset + J1 * DeltaSec);
    Velocity = Decay * (Velocity - J1 * HalfDamping * DeltaSec);
}

template <typename ValueType>
void DampSpringOf(
    ValueType& Value,
    ValueType& Velocity,
    const ValueType& Goal,
    f32 HalfLifeSec,
    f32 DeltaSec
) noexcept {
    ValueType Offset = Value - Goal;
    DecaySpringOf(Offset, Velocity, HalfLifeSec, DeltaSec);
    Value = Goal + Offset;
}

}  // namespace

f32 HalfLifeToDamping(f32 HalfLifeSec) noexcept {
    return (4.0f * std::numbers::ln2_v<f32>) / (std::max(0.0f, HalfLifeSec) + 1e-5f);
}

void DecaySpring(core::Vec3& Offset, core::Vec3& Velocity, f32 HalfLifeSec, f32 DeltaSec) noexcept {
    DecaySpringOf(Offset, Velocity, HalfLifeSec, DeltaSec);
}

void DecaySpring(f32& Offset, f32& Velocity, f32 HalfLifeSec, f32 DeltaSec) noexcept {
    DecaySpringOf(Offset, Velocity, HalfLifeSec, DeltaSec);
}

void DampSpring(f32& Value, f32& Velocity, f32 Goal, f32 HalfLifeSec, f32 DeltaSec) noexcept {
    DampSpringOf(Value, Velocity, Goal, HalfLifeSec, DeltaSec);
}

void DampSpring(
    core::Vec2& Value,
    core::Vec2& Velocity,
    const core::Vec2& Goal,
    f32 HalfLifeSec,
    f32 DeltaSec
) noexcept {
    DampSpringOf(Value, Velocity, Goal, HalfLifeSec, DeltaSec);
}

void DampSpring(
    core::Vec3& Value,
    core::Vec3& Velocity,
    const core::Vec3& Goal,
    f32 HalfLifeSec,
    f32 DeltaSec
) noexcept {
    DampSpringOf(Value, Velocity, Goal, HalfLifeSec, DeltaSec);
}

core::Vec3 QuatToScaledAngleAxis(const core::Quat& Rotation) noexcept {
    const core::Quat Shortest = ShortestWay(Rotation);
    const core::Vec3 Imaginary{Shortest.x, Shortest.y, Shortest.z};
    const f32 SinHalf = glm::length(Imaginary);
    if (SinHalf < 1e-8f) {
        return Imaginary * 2.0f;
    }
    const f32 Angle = 2.0f * std::atan2(SinHalf, Shortest.w);
    return Imaginary * (Angle / SinHalf);
}

core::Quat ScaledAngleAxisToQuat(const core::Vec3& ScaledAxis) noexcept {
    const f32 Angle = glm::length(ScaledAxis);
    if (Angle < 1e-8f) {
        return core::SafeNormalizeQuat(core::Quat{1.0f, ScaledAxis.x * 0.5f, ScaledAxis.y * 0.5f, ScaledAxis.z * 0.5f});
    }
    const f32 HalfAngle = Angle * 0.5f;
    const core::Vec3 Axis = ScaledAxis / Angle;
    const f32 SinHalf = std::sin(HalfAngle);
    return core::Quat{std::cos(HalfAngle), Axis.x * SinHalf, Axis.y * SinHalf, Axis.z * SinHalf};
}

void BeginPoseInertialization(
    std::span<const JointLocalTransform> CurrentPose,
    std::span<const JointLocalTransform> PreviousPose,
    std::span<const JointLocalTransform> DestinationPose,
    f32 DeltaSec,
    PoseInertializationState& State,
    std::span<const JointLocalTransform> DestinationPreviousPose
) {
    const usize JointCount = DestinationPose.size();
    if (CurrentPose.size() != JointCount || JointCount == 0) {
        State.Active = false;
        return;
    }
    const bool HasVelocity = (PreviousPose.size() == JointCount) && DeltaSec > 1e-5f;
    const bool HasDestinationVelocity = HasVelocity && DestinationPreviousPose.size() == JointCount;
    const f32 InverseDelta = HasVelocity ? (1.0f / DeltaSec) : 0.0f;
    State.RotationOffsets.resize(JointCount);
    State.RotationVelocities.resize(JointCount);
    State.TranslationOffsets.resize(JointCount);
    State.TranslationVelocities.resize(JointCount);
    for (usize Joint = 0; Joint < JointCount; ++Joint) {
        const JointLocalTransform& Current = CurrentPose[Joint];
        const JointLocalTransform& Destination = DestinationPose[Joint];
        const JointLocalTransform& Base = HasDestinationVelocity ? DestinationPreviousPose[Joint] : Destination;
        State.RotationOffsets[Joint] = QuatToScaledAngleAxis(Current.Rotation * glm::inverse(Base.Rotation));
        State.TranslationOffsets[Joint] = Current.Translation - Base.Translation;
        if (HasVelocity) {
            const JointLocalTransform& Previous = PreviousPose[Joint];
            State.RotationVelocities[Joint] =
                QuatToScaledAngleAxis(Current.Rotation * glm::inverse(Previous.Rotation)) * InverseDelta;
            State.TranslationVelocities[Joint] = (Current.Translation - Previous.Translation) * InverseDelta;
            if (HasDestinationVelocity) {
                State.RotationVelocities[Joint] -=
                    QuatToScaledAngleAxis(Destination.Rotation * glm::inverse(Base.Rotation)) * InverseDelta;
                State.TranslationVelocities[Joint] -= (Destination.Translation - Base.Translation) * InverseDelta;
            }
        } else {
            State.RotationVelocities[Joint] = core::Vec3{0.0f};
            State.TranslationVelocities[Joint] = core::Vec3{0.0f};
        }
        if (!core::IsFiniteVec3(State.RotationOffsets[Joint]) || !core::IsFiniteVec3(State.RotationVelocities[Joint]) ||
            !core::IsFiniteVec3(State.TranslationOffsets[Joint]) ||
            !core::IsFiniteVec3(State.TranslationVelocities[Joint])) {
            State.RotationOffsets[Joint] = core::Vec3{0.0f};
            State.RotationVelocities[Joint] = core::Vec3{0.0f};
            State.TranslationOffsets[Joint] = core::Vec3{0.0f};
            State.TranslationVelocities[Joint] = core::Vec3{0.0f};
        }
    }
    State.Active = true;
}

void StepPoseInertialization(PoseInertializationState& State, f32 HalfLifeSec, f32 DeltaSec) {
    StepPoseInertialization(State, {}, HalfLifeSec, DeltaSec);
}

void StepPoseInertialization(
    PoseInertializationState& State,
    std::span<const f32> JointHalfLifeSec,
    f32 HalfLifeSec,
    f32 DeltaSec
) {
    if (!State.Active || !(DeltaSec > 0.0f)) {
        return;
    }
    const bool PerJoint = JointHalfLifeSec.size() == State.RotationOffsets.size();
    bool Settled = true;
    for (usize Joint = 0; Joint < State.RotationOffsets.size(); ++Joint) {
        const f32 JointHalfLife = PerJoint ? JointHalfLifeSec[Joint] : HalfLifeSec;
        DecaySpring(State.RotationOffsets[Joint], State.RotationVelocities[Joint], JointHalfLife, DeltaSec);
        DecaySpring(State.TranslationOffsets[Joint], State.TranslationVelocities[Joint], JointHalfLife, DeltaSec);
        Settled = Settled && glm::length(State.RotationOffsets[Joint]) < SettledRotationRad &&
            glm::length(State.RotationVelocities[Joint]) < SettledRotationVelocityRad &&
            glm::length(State.TranslationOffsets[Joint]) < SettledTranslationM &&
            glm::length(State.TranslationVelocities[Joint]) < SettledTranslationVelocityMps;
    }
    if (Settled) {
        State.Active = false;
    }
}

void ApplyPoseInertialization(const PoseInertializationState& State, std::span<JointLocalTransform> InOutPose) {
    if (!State.Active || State.RotationOffsets.size() != InOutPose.size()) {
        return;
    }
    for (usize Joint = 0; Joint < InOutPose.size(); ++Joint) {
        JointLocalTransform& Pose = InOutPose[Joint];
        Pose.Rotation = core::SafeNormalizeQuat(ScaledAngleAxisToQuat(State.RotationOffsets[Joint]) * Pose.Rotation);
        Pose.Translation += State.TranslationOffsets[Joint];
    }
}

}  // namespace plana::anim
