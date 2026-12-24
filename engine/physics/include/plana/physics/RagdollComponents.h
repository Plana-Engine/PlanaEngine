#pragma once

#include <algorithm>
#include <array>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>

#include "plana/asset/HumanoidTypes.h"
#include "plana/core/Angle.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/world/Entity.h"

namespace plana::platform {
class VirtualFileSystem;
}

namespace plana::physics {

enum class RagdollState : u8 {
    Inactive = 0,
    ActivePhysics = 1,
    RecoveringFront = 2,
    RecoveringBack = 3,
};

inline constexpr usize RagdollLimbCount = 11u;

struct RagdollLimbPose {
    asset::HumanoidBoneId Bone = asset::HumanoidBoneId::Hips;
    i32 SkeletonJointIndex = -1;
    core::WorldPosition64 WorldPosition{0.0, 0.0, 0.0};
    core::Quat WorldRotation{1.0f, 0.0f, 0.0f, 0.0f};
};

inline constexpr f32 RagdollDefaultBoundsRadiusM = 1.25f;
inline constexpr f32 RagdollRecoveringBoundsRadiusM = 1.85f;

struct PhysicsWriteKey;

struct RagdollComponent {
    bool Enabled = true;
    bool AutoRecoverWhenSettled = true;

    f32 TotalMassKg = 75.0f;
    f32 LinearDampingPerSec = 0.10f;
    f32 AngularDampingPerSec = 0.50f;
    f32 Friction = 0.68f;
    f32 Restitution = 0.06f;
    f32 JointMaxFrictionTorqueNm = 1.5f;

    f32 PelvisRadiusM = 0.135f;
    f32 TorsoRadiusM = 0.145f;
    f32 HeadRadiusM = 0.105f;
    f32 UpperArmRadiusM = 0.055f;
    f32 LowerArmRadiusM = 0.048f;
    f32 UpperLegRadiusM = 0.078f;
    f32 LowerLegRadiusM = 0.062f;

    core::Degrees SpineConeDeg{32.0f};
    core::Degrees SpineTwistDeg{22.0f};
    core::Degrees NeckConeDeg{36.0f};
    core::Degrees NeckTwistDeg{35.0f};
    core::Degrees ShoulderConeDeg{90.0f};
    core::Degrees ShoulderTwistDeg{42.0f};
    core::Degrees ElbowMaxBendDeg{132.0f};
    core::Degrees HipConeDeg{50.0f};
    core::Degrees HipTwistDeg{35.0f};
    core::Degrees KneeMaxBendDeg{110.0f};
    core::Degrees HingeMinAngleDeg{-3.0f};
    f32 HingeFrictionScale = 0.65f;

    f32 TorsoImpulseFraction = 0.40f;
    f32 FallbackGroundOffsetM = 0.12f;
    f32 MinActiveDurationSec = 0.60f;
    f32 SettleLinearSpeedMps = 0.30f;
    f32 SettleAngularSpeedRad = 0.55f;
    f32 SettleRequiredDurationSec = 0.50f;
    f32 GetUpDurationSec = 0.85f;

    [[nodiscard]] bool operator==(const RagdollComponent&) const = default;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct RagdollRuntimeComponent {
    using WriteKey = PhysicsWriteKey;
    using RuntimeOf = RagdollComponent;

    RagdollState State = RagdollState::Inactive;
    f32 ActiveTimerSec = 0.0f;
    f32 SettledTimerSec = 0.0f;
    f32 RecoveryTimerSec = 0.0f;
    f32 MaxLimbLinearSpeedMps = 0.0f;
    f32 CurrentBoundsRadiusM = RagdollDefaultBoundsRadiusM;

    [[nodiscard]] bool IsPhysicsActive() const noexcept {
        return State == RagdollState::ActivePhysics;
    }

    [[nodiscard]] bool IsRecovering() const noexcept {
        return State == RagdollState::RecoveringFront || State == RagdollState::RecoveringBack;
    }

    [[nodiscard]] f32 GetDrawBoundsRadiusM() const noexcept {
        if (IsPhysicsActive()) {
            return CurrentBoundsRadiusM;
        }
        return IsRecovering() ? std::max(RagdollRecoveringBoundsRadiusM, CurrentBoundsRadiusM) : 0.0f;
    }

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

}  // namespace plana::physics
