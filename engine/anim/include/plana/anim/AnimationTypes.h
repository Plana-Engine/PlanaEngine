#pragma once

#include <cmath>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/world/Entity.h"
#include "plana/world/EntityRef.h"

namespace plana::anim {

[[nodiscard]] constexpr bool IsValidJointIndex(i32 Index, usize Count) noexcept {
    return Index >= 0 && std::cmp_less(Index, Count);
}

// 1 / Scale, with 1 for an axis that is flattened to nothing.
[[nodiscard]] inline core::Vec3 SafeInverseScale(const core::Vec3& Scale) noexcept {
    const auto Invert = [](f32 Axis) {
        return std::abs(Axis) > 1e-5f ? 1.0f / Axis : 1.0f;
    };
    return core::Vec3{Invert(Scale.x), Invert(Scale.y), Invert(Scale.z)};
}

struct JointLocalTransform {
    core::Vec3 Translation{0.0f, 0.0f, 0.0f};
    core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 Scale{1.0f, 1.0f, 1.0f};

    [[nodiscard]] core::Mat4 ToMatrix() const noexcept {
        return core::ComposeTransform(Translation, Rotation, Scale);
    }
};

struct TwoBoneIkTarget {
    bool Enabled = false;
    i32 RootJointIndex = -1;
    i32 MidJointIndex = -1;
    i32 EndJointIndex = -1;
    core::Vec3 TargetModelPosition{0.0f, 0.0f, 0.0f};
    core::Vec3 PoleVectorModelDirection = core::Axis::Forward;
    // The limb bends where its pose bends. The pole vector is where its bind pose bends, for a straight limb.
    bool KeepsPosedBend = false;
    f32 Weight = 1.0f;

    bool AlignEndNormal = false;
    core::Vec3 TargetEndModelNormal = core::Axis::Up;
    f32 MaxEndTiltRad = 0.610865f;

    bool OverrideEndModelRotation = false;
    core::Quat TargetEndModelRotation{1.0f, 0.0f, 0.0f, 0.0f};
    f32 EndRotationWeight = 0.0f;
};

struct LookAtIkTarget {
    bool Enabled = false;
    i32 UpperChestJointIndex = -1;
    i32 NeckJointIndex = -1;
    i32 HeadJointIndex = -1;
    i32 LeftEyeJointIndex = -1;
    i32 RightEyeJointIndex = -1;
    core::Vec3 TargetModelPosition{0.0f, 1.6f, -2.0f};
    f32 Weight = 1.0f;
    f32 MaxYawRad = 1.308997f;
    f32 MaxPitchRad = 0.872665f;
    bool HasHeadTPoseModelRotation = false;
    core::Quat HeadTPoseModelRotation{1.0f, 0.0f, 0.0f, 0.0f};
};

struct ActiveMorphWeightEntry {
    std::string MeshLogicalPath;
    std::string MorphTargetName;
    i32 MorphTargetIndex = -1;
    f32 Weight = 0.0f;
};

struct RootMotionDelta {
    bool Active = false;
    core::Vec3 LocalTranslationDelta{0.0f, 0.0f, 0.0f};
    f32 YawDeltaRad = 0.0f;
    bool TurnActive = false;
    f32 TurnYawDeltaRad = 0.0f;
};

struct AnimationNotifyMessage {
    using IsMessage = std::true_type;

    world::EntityRef Source{};
    core::StringId EventName;
    f32 NormalizedPhase = 0.0f;
    f32 LocomotionSpeedMps = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct RagdollLimbWorldPose {
    i32 JointIndex = -1;
    core::WorldPosition64 WorldPosition{0.0, 0.0, 0.0};
    core::Quat WorldRotation{1.0f, 0.0f, 0.0f, 0.0f};
};

struct JointCapsule {
    usize Joint = 0;
    core::Vec3 StartM{0.0f, 0.0f, 0.0f};
    core::Vec3 EndM{0.0f, 0.0f, 0.0f};
    f32 StartRadiusM = 0.0f;
    f32 EndRadiusM = 0.0f;
    bool FlatEnds = false;
};

struct AnimationWorkerScratch {
    std::vector<JointLocalTransform> PoseA;
    std::vector<JointLocalTransform> PoseB;
    std::vector<JointLocalTransform> PoseC;
    std::vector<JointLocalTransform> PoseD;
    std::vector<JointLocalTransform> TransitionSource;
    std::vector<JointLocalTransform> TransitionSourcePrevious;
    std::vector<JointLocalTransform> TransitionClipPrevious;
    std::vector<JointLocalTransform> TransitionClipNow;
    std::vector<JointLocalTransform> SourceLocalPose;
    std::vector<core::Mat4> SourceModelMatrices;
    std::vector<core::Vec3> TargetModelPositionsM;
    std::vector<core::Quat> TargetModelRotations;
    std::vector<core::Vec3> TargetModelScales;
    std::vector<JointCapsule> TargetModelBody;
    std::vector<f32> BoneMask;
    std::vector<f32> JointHalfLifeSec;
    std::vector<f32> BlendWeights;
    std::vector<u8> ExcludedMotionSources;
    bool SampledRetargetedClip = false;
};

}  // namespace plana::anim
