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

// Culling sphere radius around the entity while the ragdoll is not simulating (standing pose).
inline constexpr f32 RagdollDefaultBoundsRadiusM = 1.25f;
// Smallest culling sphere radius while the character gets up (limbs swing out of the standing bounds).
inline constexpr f32 RagdollRecoveringBoundsRadiusM = 1.85f;

struct PhysicsWriteKey;

// A character's ragdoll setup (AGENTS.md rule `write-owner`: others write it, physics reads it). Turning it on and
// ending it early are RagdollActivateRequest / RagdollRecoverRequest; its simulation is RagdollRuntimeComponent.
struct RagdollComponent {
    bool Enabled = true;
    bool AutoRecoverWhenSettled = true;

    // The body (masses, capsule radii), its SwingTwist / Hinge joint limits, the impact share and the settle and get-up
    // timing. A change while the ragdoll simulates takes effect on its friction, damping and mass at once; the rest at
    // the next activation.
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

    core::Degrees SpineConeDeg{28.0f};
    core::Degrees SpineTwistDeg{22.0f};
    core::Degrees NeckConeDeg{36.0f};
    core::Degrees NeckTwistDeg{35.0f};
    core::Degrees ShoulderConeDeg{75.0f};
    core::Degrees ShoulderTwistDeg{42.0f};
    core::Degrees ElbowMaxBendDeg{132.0f};
    core::Degrees HipConeDeg{55.0f};
    core::Degrees HipTwistDeg{28.0f};
    core::Degrees KneeMaxBendDeg{135.0f};
    core::Degrees HingeMinAngleDeg{-3.0f};
    f32 HingeFrictionScale = 0.65f;

    f32 TorsoImpulseFraction = 0.55f;
    f32 FallbackGroundOffsetM = 0.12f;
    f32 MinActiveDurationSec = 0.60f;
    f32 SettleLinearSpeedMps = 0.30f;
    f32 SettleAngularSpeedRad = 0.55f;
    f32 SettleRequiredDurationSec = 0.50f;
    f32 GetUpDurationSec = 0.85f;

    [[nodiscard]] bool operator==(const RagdollComponent&) const = default;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The ragdoll simulation of a RagdollComponent entity (runtime only, never saved). Physics adds it; others read it.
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

    // The culling sphere radius the drawn mesh needs while the ragdoll moves it out of its standing bounds: the limbs'
    // reach while simulating, at least RagdollRecoveringBoundsRadiusM while getting up, 0 (the mesh's own bounds)
    // otherwise.
    [[nodiscard]] f32 GetDrawBoundsRadiusM() const noexcept {
        if (IsPhysicsActive()) {
            return CurrentBoundsRadiusM;
        }
        return IsRecovering() ? std::max(RagdollRecoveringBoundsRadiusM, CurrentBoundsRadiusM) : 0.0f;
    }

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

}  // namespace plana::physics
