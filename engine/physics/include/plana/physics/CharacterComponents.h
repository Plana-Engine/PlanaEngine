#pragma once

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

// A capsule character that physics moves (Jolt CharacterVirtual): its size and how it moves, per character (a prefab
// keeps a kind of character's values). What it is asked to do each tick is CharacterMoveInputComponent (none: it
// stands still), a jump is a CharacterJumpRequest, and the movement physics produces is
// CharacterControllerRuntimeComponent.
struct CharacterControllerComponent {
    bool Enabled = true;

    f32 CapsuleRadiusM = 0.35f;
    f32 StandingCapsuleHalfHeightM = 0.55f;
    f32 CrouchCapsuleHalfHeightM = 0.25f;
    f32 CharacterMassKg = 75.0f;
    f32 MaxPushStrengthN = 950.0f;

    f32 WalkSpeedMps = 1.6f;
    f32 SprintSpeedMps = 4.0f;
    f32 CrouchSpeedMps = 1.6f;

    f32 GroundAccelerationMps2 = 34.0f;
    f32 GroundDecelerationMps2 = 28.0f;
    f32 AirControlAccelerationMps2 = 10.0f;
    f32 GroundTurnFrictionPerSec = 0.0f;
    bool FaceBeforeAccelerating = false;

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

[[nodiscard]] core::GroundMoveLimits GroundMoveLimitsOf(const CharacterControllerComponent& Character);

struct CharacterMoveInputComponent {
    core::Vec2 MoveInput{0.0f, 0.0f};
    core::Radians ReferenceYawRad{0.0f};
    f32 MoveSpeedMps = 1.6f;
    bool Crouch = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct CharacterExternalControlComponent {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The movement physics produced for a CharacterControllerComponent this tick, and the state the next tick reads back
// (runtime only, never saved), so the Jolt CharacterVirtual can be rebuilt from the world at any time without losing a
// buffered jump or a crouch. Physics adds it to every character; others read it.
struct CharacterControllerRuntimeComponent {
    using WriteKey = PhysicsWriteKey;
    using RuntimeOf = CharacterControllerComponent;

    CharacterMovementState State = CharacterMovementState::Grounded;
    core::Vec3 VelocityMps{0.0f, 0.0f, 0.0f};
    f32 HorizontalSpeedMps = 0.0f;
    bool IsGrounded = false;
    // Off the ground only for a step down: still within coyote time, with ground at most StickToFloorStepDownM below.
    // Animation keeps walking through it instead of starting a fall.
    bool SteppingDown = false;
    SurfaceType GroundSurface = SurfaceType::Default;
    f32 StateTimerSec = 0.0f;
    f32 RecoveryDurationSec = 0.85f;

    f32 CoyoteTimerSec = 0.0f;
    f32 JumpBufferTimerSec = 0.0f;
    f32 JumpTakeoffTimerSec = 0.0f;
    bool UsingCrouchShape = false;
    core::Vec3 BlockedVelocityMps{0.0f, 0.0f, 0.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

}  // namespace plana::physics
