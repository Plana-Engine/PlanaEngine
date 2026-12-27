#pragma once

#include <optional>

#include "plana/core/Angle.h"
#include "plana/core/GroundMotion.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/physics/SurfaceType.h"
#include "plana/world/Entity.h"

namespace plana::physics {

enum class CharacterMovementState : u8 {
    Grounded = 0,
    Jumping = 1,
    Falling = 2,
    Crouching = 3,
    ExternalControl = 4,
    Ragdoll = 5,
    RecoveringFromRagdoll = 6,
};

struct PhysicsWriteKey;

struct CharacterControllerComponent {
    bool Enabled = true;

    f32 CapsuleRadiusM = 0.35f;
    f32 StandingCylinderHalfHeightM = 0.55f;
    f32 CrouchCylinderHalfHeightM = 0.25f;
    f32 CharacterMassKg = 75.0f;
    f32 MaxPushStrengthN = 950.0f;
    bool CollidesWithCharacters = true;

    f32 WalkSpeedMps = 1.6f;
    f32 SprintSpeedMps = 4.0f;
    f32 CrouchSpeedMps = 1.6f;

    f32 GroundAccelerationMps2 = 34.0f;
    f32 GroundFullSpeedSec = 0.0f;
    f32 GroundDecelerationMps2 = 28.0f;
    f32 AirControlAccelerationMps2 = 10.0f;
    f32 GroundTurnFrictionPerSec = 0.0f;
    bool FaceBeforeAccelerating = false;
    // Multiplies acceleration and braking on the ground while CharacterMoveInputComponent::FacingYawRad is set.
    f32 FacingResponseScale = 1.0f;

    f32 JumpVelocityMps = 5.4f;
    f32 CoyoteTimeSec = 0.12f;
    f32 JumpBufferTimeSec = 0.12f;
    f32 JumpTakeoffDelaySec = 0.0f;
    f32 GravityScale = 1.25f;

    core::Degrees MaxSlopeAngleDeg{45.0f};
    f32 MaxStepHeightM = 0.42f;
    f32 StickToFloorStepDownM = 0.45f;
    f32 PerchRadiusM = 0.1f;
    f32 TurnSpeedDegPerSec = 540.0f;
    f32 TurnFollowsAnimationBlend = 0.0f;

    [[nodiscard]] bool operator==(const CharacterControllerComponent&) const = default;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct CharacterMoveInputComponent {
    core::Vec2 MoveInput{0.0f, 0.0f};
    core::Radians ReferenceYawRad{0.0f};
    // World yaw to face whatever the move direction, also while standing still. Empty: turns toward the move.
    std::optional<core::Radians> FacingYawRad;
    f32 MoveSpeedMps = 1.6f;
    bool Crouch = false;

    [[nodiscard]] core::Vec3 WorldMoveInput() const noexcept {
        return (core::YawRight(ReferenceYawRad.Value) * MoveInput.x) +
            (core::YawForward(ReferenceYawRad.Value) * MoveInput.y);
    }

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

[[nodiscard]] core::GroundMoveLimits GroundMoveLimitsOf(
    const CharacterControllerComponent& Character,
    const CharacterMoveInputComponent& MoveInput
);

struct CharacterExternalControlComponent {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct CharacterControllerRuntimeComponent {
    using WriteKey = PhysicsWriteKey;
    using RuntimeOf = CharacterControllerComponent;

    CharacterMovementState State = CharacterMovementState::Grounded;
    core::Vec3 VelocityMps{0.0f, 0.0f, 0.0f};
    // Of the ground under the character, zero in the air: a lift or a moving platform carries it at this velocity.
    core::Vec3 GroundVelocityMps{0.0f, 0.0f, 0.0f};
    // How far that ground has carried the character since it was made; only the change between two ticks has a meaning.
    core::DVec3 GroundTravelM{0.0, 0.0, 0.0};
    // Over that ground: zero for a character that stands on a moving platform.
    f32 SpeedOverGroundMps = 0.0f;
    bool IsGrounded = false;
    SurfaceType GroundSurface = SurfaceType::Default;

    f32 CoyoteRemainingSec = 0.0f;
    f32 JumpBufferRemainingSec = 0.0f;
    f32 JumpTakeoffRemainingSec = 0.0f;
    bool UsingCrouchShape = false;
    bool IsLaunched = false;  // from a CharacterLaunchRequest until it lands
    core::Vec3 BlockedVelocityMps{0.0f, 0.0f, 0.0f};

    // The velocity it moves with over the ground, without what carries it.
    [[nodiscard]] core::Vec3 MoveVelocityMps() const noexcept {
        return VelocityMps - GroundVelocityMps;
    }

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

}  // namespace plana::physics
