#pragma once

#include <optional>

#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/world/EntityRef.h"

namespace plana::physics {

struct CharacterJumpRequest {
    world::EntityRef Target{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct CharacterLaunchRequest {
    world::EntityRef Target{};
    core::Vec3 VelocityMps{0.0f, 0.0f, 0.0f};
    bool KeepHorizontal = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct CharacterRootMotionRequest {
    world::EntityRef Target{};
    core::Vec3 WorldDeltaM{0.0f, 0.0f, 0.0f};
    f32 YawDeltaRad = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct CharacterAnimationTurnRequest {
    world::EntityRef Target{};
    f32 YawDeltaRad = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct RagdollActivateRequest {
    world::EntityRef Target{};
    core::Vec3 ImpulseNs{0.0f, 0.0f, 0.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct RagdollRecoverRequest {
    world::EntityRef Target{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct BodyImpulseRequest {
    world::EntityRef Target{};
    core::Vec3 ImpulseNs{0.0f, 0.0f, 0.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct BodyBuoyancyRequest {
    world::EntityRef Target{};
    core::WorldPosition64 WaterSurface{};
    core::Vec3 WaterNormal = core::Axis::Up;
    core::Vec3 WaterVelocityMps{0.0f, 0.0f, 0.0f};
    bool WaterHasWaves = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct TeleportRequest {
    world::EntityRef Target{};
    core::WorldPosition64 Position{};
    core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct SetBodyVelocityRequest {
    world::EntityRef Target{};
    // Left out, the body keeps the one it has.
    std::optional<core::Vec3> LinearVelocityMps;
    std::optional<core::Vec3> AngularVelocityRadPerSec;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

}  // namespace plana::physics
