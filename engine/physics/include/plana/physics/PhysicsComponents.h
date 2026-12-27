#pragma once

#include <string>
#include <vector>

#include "plana/core/AssetPath.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/physics/PhysicsTypes.h"

namespace plana::physics {

struct RigidBodyComponent {
    BodyMotionKind MotionKind = BodyMotionKind::Dynamic;
    f32 MassKg = 25.0f;
    f32 LinearDampingPerSec = 0.05f;
    f32 AngularDampingPerSec = 0.05f;
    f32 GravityScale = 1.0f;
    bool AllowSleeping = true;
    bool ContinuousCollisionDetection = false;
    core::Vec3 InitialLinearVelocityMps{0.0f, 0.0f, 0.0f};
    core::Vec3 InitialAngularVelocityRadPerSec{0.0f, 0.0f, 0.0f};
    bool Enabled = true;

    bool operator==(const RigidBodyComponent&) const = default;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct LockedAxesComponent {
    bool LockTranslationX = false;
    bool LockTranslationY = false;
    bool LockTranslationZ = false;
    bool LockRotationX = false;
    bool LockRotationY = false;
    bool LockRotationZ = false;

    bool operator==(const LockedAxesComponent&) const = default;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct PhysicsWriteKey;

struct RigidBodyRuntimeComponent {
    using WriteKey = PhysicsWriteKey;
    using RuntimeOf = RigidBodyComponent;

    core::Vec3 LinearVelocityMps{0.0f, 0.0f, 0.0f};
    core::Vec3 AngularVelocityRadPerSec{0.0f, 0.0f, 0.0f};
    bool HadBody = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ColliderComponent {
    ColliderShapeKind Shape = ColliderShapeKind::Box;
    core::StringId Layer = DefaultPhysicsLayer;
    core::Vec3 HalfExtentsM{0.5f, 0.5f, 0.5f};
    f32 RadiusM = 0.5f;
    f32 CylinderHalfHeightM = 0.5f;
    core::Vec3 LocalOffsetM{0.0f, 0.0f, 0.0f};
    core::Quat LocalRotation{1.0f, 0.0f, 0.0f, 0.0f};
    SurfaceType Surface = SurfaceType::Default;
    f32 OverrideFriction = -1.0f;
    f32 OverrideRestitution = -1.0f;
    core::MeshPath MeshAssetPath;
    core::TerrainPath TerrainAssetPath;
    bool Enabled = true;

    bool operator==(const ColliderComponent&) const = default;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct SensorComponent {
    std::vector<core::StringId> DetectLayers;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct SensorRuntimeComponent {
    using WriteKey = PhysicsWriteKey;
    using RuntimeOf = SensorComponent;

    std::vector<world::EntityRef> Inside;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

}  // namespace plana::physics
