#pragma once

#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/world/EntityRef.h"

// One-shot physics commands (World::SendRequest). Lasting physics state is a component field instead: a body's
// velocity is RigidBodyComponent::LinearVelocity / AngularVelocityRad, and moving a body or character is writing its
// Transform.
namespace plana::physics {

// Starts a jump of Target's character (buffered for CharacterTuningParams::JumpBufferTimeSec). Taken by physics.step.
struct CharacterJumpRequest {
    world::EntityRef Target{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Moves Target's character by the animation's root motion this step instead of its MoveInput (runtime
// root-motion handoff). Taken by physics.step; several in one tick add up.
struct CharacterRootMotionRequest {
    world::EntityRef Target{};
    core::Vec3 WorldDeltaM{0.0f, 0.0f, 0.0f};
    f32 YawDeltaRad = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The animation's own turn this step (RootMotionDelta::TurnYawDeltaRad), which the character's facing follows by
// CharacterTuningParams::TurnFollowsAnimationBlend. Taken by physics.step; several in one tick add up.
struct CharacterAnimationTurnRequest {
    world::EntityRef Target{};
    f32 YawDeltaRad = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Turns Target's Ragdoll on with ImpulseNs spread over its limbs, or pushes an active ragdoll by ImpulseNs. Taken by
// runtime.ragdoll_activation.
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

// Sets or releases Target's parking brake (a vehicle starts parked, and throttle or brake input releases it). Taken by
// physics.step.
struct VehicleParkingBrakeRequest {
    world::EntityRef Target{};
    bool Engaged = true;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// An impulse on Target's dynamic body (or active ragdoll), applied before the physics step. Taken by physics.step.
struct BodyImpulseRequest {
    world::EntityRef Target{};
    core::Vec3 ImpulseNs{0.0f, 0.0f, 0.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

}  // namespace plana::physics
