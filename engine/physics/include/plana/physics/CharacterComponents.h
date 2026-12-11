#pragma once

#include <string>
#include <string_view>
#include <unordered_map>

#include "plana/core/Angle.h"
#include "plana/core/GroundMotion.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/physics/SurfaceType.h"
#include "plana/world/Entity.h"
#include "plana/world/ProfileTuningStore.h"

namespace plana::platform {
class VirtualFileSystem;
}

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

struct CharacterTuningParams {
    f32 CapsuleRadiusM = 0.35f;
    f32 StandingCapsuleHalfHeightM = 0.55f;
    f32 CrouchCapsuleHalfHeightM = 0.25f;
    f32 CharacterMassKg = 75.0f;
    f32 MaxPushStrengthN = 950.0f;

    f32 GroundAccelerationMps2 = 34.0f;
    f32 GroundDecelerationMps2 = 28.0f;
    f32 AirControlAccelerationMps2 = 10.0f;
    // How fast ground velocity turns toward the input direction keeping its speed (share of the angle per second,
    // turns up to about 100 degrees; 0 = off: velocity only accelerates straight at the wanted velocity, so turning
    // slows the character down). A reversal still brakes and accelerates back.
    f32 GroundTurnFrictionPerSec = 0.0f;
    // Speed up only as far as the body faces the input, so a start away from the facing turns first (pivot start).
    bool FaceBeforeAccelerating = false;

    f32 JumpVelocityMps = 5.4f;
    f32 CoyoteTimeSec = 0.12f;
    f32 JumpBufferTimeSec = 0.12f;
    // Time on the ground from a jump press to leaving it: the push-off the jump animation shows (0 = at once).
    f32 JumpTakeoffDelaySec = 0.0f;
    f32 GravityScale = 1.25f;

    // Steepest walkable ground, 45 degrees as in Unity (CharacterController.slopeLimit) and Godot (floor_max_angle).
    core::Degrees MaxSlopeAngleDeg{45.0f};
    // Step-up height. The round bottom of the capsule then rides up an edge about 0.1 m higher, so ledges up to
    // roughly this + 0.1 m are walked onto (the Third Person Sample's 0.45 m ledge is).
    f32 MaxStepHeightM = 0.42f;
    f32 StickToFloorStepDownM = 0.45f;
    // How far the capsule axis may hang past a ledge edge it stands on, like Unreal's perch radius. The round bottom
    // of the capsule rests on an edge anywhere under it, so without this limit a character standing with its axis
    // past the edge hangs in the air beside the ledge. Further out it slides off unless it is steering onto the ledge.
    f32 PerchRadiusM = 0.1f;
    f32 TurnSpeedDegPerSec = 540.0f;
    // Who turns the body while it moves: 0 = the capsule turns itself at TurnSpeedDegPerSec and the animation is
    // warped onto it (quick, game-like); 1 = the capsule turns as far as the animation's own turn does (a motion
    // matching pivot sets the pace; slower, like the captured person). Values between mix the two. An animation
    // that reports no turn of its own (a blend space) leaves the capsule turning itself.
    f32 TurnFollowsAnimationBlend = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct CharacterTuningTraits {
    using Params = CharacterTuningParams;
    static constexpr world::ProfileTuningPolicy Policy{};
    [[nodiscard]] static std::string_view DomainKey() noexcept {
        return "character";
    }
    [[nodiscard]] static core::Result<void> Validate(const Params& Candidate);
};

// Named-profile `Tuning` store for CharacterTuningParams (see world::ProfileTuningStore).
using CharacterTuningStore = world::ProfileTuningStore<CharacterTuningTraits>;

// The ground rules a character with this tuning moves by (on full-grip ground).
[[nodiscard]] core::GroundMoveLimits GroundMoveLimitsOf(const CharacterTuningParams& Tuning);

// Defined in engine/physics/src only: World gives a writable physics *RuntimeComponent to the caller passing one.
struct PhysicsWriteKey;

// A capsule character that physics moves (Jolt CharacterVirtual): its settings only. What it is asked to do each tick
// is CharacterMoveInputComponent (none: it stands still), a jump is a CharacterJumpRequest, and the movement physics
// produces is CharacterControllerRuntimeComponent.
struct CharacterControllerComponent {
    bool Enabled = true;
    core::StringId TuningProfile = world::DefaultTuningProfile;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Where a character is asked to move this tick, like Unreal's AddMovementInput: the player's input system or an AI
// writes it, physics only reads it (AGENTS.md rule `write-owner`). A character without one has no intent and stands
// still. Who steers the character, and which button means which speed, is game code
// (gameplay::ApplyPlayerCharacterInput is the usual on-foot player version).
struct CharacterMoveInputComponent {
    // Where to move, relative to ReferenceYawRad (x = right, y = forward). Its length, up to 1, is the share of
    // MoveSpeedMps to reach.
    core::Vec2 MoveInput{0.0f, 0.0f};
    core::Radians ReferenceYawRad{0.0f};
    // Ground speed a full-length MoveInput asks for (a walking person's by default).
    f32 MoveSpeedMps = 1.6f;
    // Use the crouching capsule while on the ground. Letting go stands back up once there is room overhead
    // (CharacterControllerRuntimeComponent.UsingCrouchShape says which capsule is in use).
    bool Crouch = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// While present, physics stops moving the character: its collision and stepping are suspended and other gameplay
// logic (mounting, cutscenes, ladders) owns the entity's Transform. Remove it to hand the character back to physics.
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
    SurfaceType GroundSurface = SurfaceType::Default;
    f32 StateTimerSec = 0.0f;
    // How long the current get-up from a ragdoll takes (set when the ragdoll recovers).
    f32 RecoveryDurationSec = 0.85f;

    f32 CoyoteTimerSec = 0.0f;
    f32 JumpBufferTimerSec = 0.0f;
    // Push-off still to go after a jump press on the ground (CharacterTuningParams::JumpTakeoffDelaySec); the jump
    // starts when it runs out.
    f32 JumpTakeoffTimerSec = 0.0f;
    bool UsingCrouchShape = false;
    // Horizontal part of VelocityMps that obstacles take away, smoothed: a character pushing against a wall keeps its
    // VelocityMps but does not travel.
    core::Vec3 BlockedVelocityMps{0.0f, 0.0f, 0.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

}  // namespace plana::physics
