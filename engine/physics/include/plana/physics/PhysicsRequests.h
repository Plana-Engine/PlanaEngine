#pragma once

#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/world/EntityRef.h"

// One-shot physics commands (World::SendRequest). Physics owns the Transform of what it moves (a dynamic rigid body, a
// character, an active ragdoll) and every rigid body's RigidBodyRuntimeComponent velocity: others move such an entity
// with a TeleportRequest and change a velocity with a SetVelocityRequest (AGENTS.md rule `write-owner`).
namespace plana::physics {

// Starts a jump of Target's character (buffered for CharacterControllerComponent::JumpBufferTimeSec). Taken by
// physics.step.
struct CharacterJumpRequest {
    world::EntityRef Target{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Moves Target's character by the animation's root motion this step instead of its CharacterMoveInput (runtime
// root-motion handoff). Taken by physics.step; several in one tick add up.
struct CharacterRootMotionRequest {
    world::EntityRef Target{};
    core::Vec3 WorldDeltaM{0.0f, 0.0f, 0.0f};
    f32 YawDeltaRad = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The animation's own turn this step (RootMotionDelta::TurnYawDeltaRad), which the character's facing follows by
// CharacterControllerComponent::TurnFollowsAnimationBlend. Taken by physics.step; several in one tick add up.
struct CharacterAnimationTurnRequest {
    world::EntityRef Target{};
    f32 YawDeltaRad = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Turns Target's Ragdoll on with ImpulseNs spread over its limbs, or pushes an active ragdoll by ImpulseNs. Taken by
// character.ragdoll_activation.
struct RagdollActivateRequest {
    world::EntityRef Target{};
    core::Vec3 ImpulseNs{0.0f, 0.0f, 0.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Ends Target's active ragdoll now and starts getting up (RagdollComponent::AutoRecoverWhenSettled does it once the
// body settles). Taken by physics.step.
struct RagdollRecoverRequest {
    world::EntityRef Target{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// An impulse on Target's dynamic body (or active ragdoll), applied before the physics step. Taken by physics.step.
struct BodyImpulseRequest {
    world::EntityRef Target{};
    core::Vec3 ImpulseNs{0.0f, 0.0f, 0.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Puts Target, an entity physics moves (TransformMovedByPhysics), at Position and Rotation and stops it: a dynamic
// body's velocity becomes zero, a character's too. Its Transform is marked teleported, so frames drawn between ticks
// show the new place without sliding there. Taken by physics.sync_from_world; the last one of a tick wins.
struct TeleportRequest {
    world::EntityRef Target{};
    core::WorldPosition64 Position{};
    core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Sets the velocity of Target's dynamic body (and wakes it). Taken by physics.sync_from_world after teleports; the
// last one of a tick wins.
struct SetVelocityRequest {
    world::EntityRef Target{};
    core::Vec3 LinearVelocityMps{0.0f, 0.0f, 0.0f};
    core::Vec3 AngularVelocityRadPerSec{0.0f, 0.0f, 0.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

}  // namespace plana::physics
