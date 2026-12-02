#pragma once

#include <array>
#include <nlohmann/json_fwd.hpp>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>

#include "plana/asset/HumanoidTypes.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/world/Entity.h"
#include "plana/world/ProfileTuningStore.h"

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

[[nodiscard]] const char* RagdollStateToString(RagdollState State) noexcept;

inline constexpr usize RagdollLimbCount = 11u;

struct RagdollLimbPose {
    asset::HumanoidBoneId Bone = asset::HumanoidBoneId::Hips;
    i32 SkeletonJointIndex = -1;
    core::WorldPos64 WorldPosition{0.0, 0.0, 0.0};
    core::Quat WorldRotation{1.0f, 0.0f, 0.0f, 0.0f};
};

// Declarative humanoid Jolt Ragdoll tuning parameters (masses, capsule radii, SwingTwist/Hinge
// limits, impact thresholds, and settle/get-up transition timing).
struct RagdollTuningParams {
    f32 TotalMassKg = 75.0f;
    f32 LinearDamping = 0.28f;
    f32 AngularDamping = 0.90f;
    f32 Friction = 0.68f;
    f32 Restitution = 0.06f;
    f32 JointMaxFrictionTorqueNm = 9.0f;

    f32 PelvisRadiusM = 0.135f;
    f32 TorsoRadiusM = 0.145f;
    f32 HeadRadiusM = 0.105f;
    f32 UpperArmRadiusM = 0.055f;
    f32 LowerArmRadiusM = 0.048f;
    f32 UpperLegRadiusM = 0.078f;
    f32 LowerLegRadiusM = 0.062f;

    f32 SpineConeDeg = 28.0f;
    f32 SpineTwistDeg = 22.0f;
    f32 NeckConeDeg = 36.0f;
    f32 NeckTwistDeg = 35.0f;
    f32 ShoulderConeDeg = 75.0f;
    f32 ShoulderTwistDeg = 42.0f;
    f32 ElbowMaxBendDeg = 132.0f;
    f32 HipConeDeg = 55.0f;
    f32 HipTwistDeg = 28.0f;
    f32 KneeMaxBendDeg = 135.0f;
    f32 HingeMinAngleDeg = -3.0f;
    f32 HingeFrictionScale = 0.65f;

    f32 DefaultImpactSpeedThresholdMps = 7.5f;
    f32 DefaultImpactImpulseThresholdNs = 420.0f;
    f32 ImpactUpwardPopImpulseNs = 180.0f;
    f32 TorsoImpulseFraction = 0.55f;
    f32 FallbackGroundOffsetM = 0.12f;
    f32 HighImpactLaunchScale = 0.95f;
    f32 HighImpactUpwardScale = 0.38f;
    f32 MinActiveDurationSec = 0.60f;
    f32 SettleLinearSpeedMps = 0.30f;
    f32 SettleAngularSpeedRad = 0.55f;
    f32 SettleRequiredDurationSec = 0.50f;
    f32 GetUpDurationSec = 0.85f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct RagdollTuningTraits {
    using Params = RagdollTuningParams;
    static constexpr world::ProfileTuningPolicy Policy{};
    [[nodiscard]] static std::string_view DomainKey() noexcept {
        return "ragdoll_tuning";
    }
    static void BuildDefaults(std::string& OutDefaultProfileName, std::unordered_map<std::string, Params>& OutProfiles);
    [[nodiscard]] static bool Validate(const Params& Candidate, std::string& OutError);
};

// Named-profile `Tuning` store for RagdollTuningParams (see world::ProfileTuningStore).
using RagdollTuningStore = world::ProfileTuningStore<RagdollTuningTraits>;

struct RagdollComponent {
    bool Enabled = true;
    std::string TuningProfile = "default";
    bool AutoTriggerOnHighImpact = true;
    bool AutoRecoverWhenSettled = true;

    // Live command triggers (settable via Gameplay, DevTools, or Agent JSON-RPC)
    bool TriggerRequested = false;
    bool RecoverRequested = false;
    core::Vec3 PendingImpulseNs{0.0f, 0.0f, 0.0f};

    // Live simulation telemetry
    RagdollState State = RagdollState::Inactive;
    f32 ActiveTimerSec = 0.0f;
    f32 SettledTimerSec = 0.0f;
    f32 RecoveryTimerSec = 0.0f;
    f32 MaxLimbLinearSpeedMps = 0.0f;
    f32 CurrentBoundsRadiusM = 1.25f;

    [[nodiscard]] bool IsPhysicsActive() const noexcept {
        return State == RagdollState::ActivePhysics;
    }

    [[nodiscard]] bool IsRecovering() const noexcept {
        return State == RagdollState::RecoveringFront || State == RagdollState::RecoveringBack;
    }

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

}  // namespace plana::physics
