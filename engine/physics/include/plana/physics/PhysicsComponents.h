#pragma once

#include <string>
#include <vector>

#include "plana/core/AssetPath.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/physics/PhysicsTypes.h"

namespace plana::physics {

struct RigidBodyComponent {
    BodyMotionKind MotionKind = BodyMotionKind::Dynamic;
    PhysicsLayer Layer = PhysicsLayer::DynamicProp;
    f32 MassKg = 25.0f;
    f32 LinearDamping = 0.05f;
    f32 AngularDamping = 0.05f;
    f32 GravityFactor = 1.0f;
    bool AllowSleeping = true;
    bool ContinuousCollisionDetection = false;
    // Dynamic: the velocity the body starts with when physics creates it. Its velocity after that is
    // RigidBodyRuntimeComponent; change it with a SetVelocityRequest (plana/physics/PhysicsRequests.h).
    core::Vec3 InitialLinearVelocityMps{0.0f, 0.0f, 0.0f};
    core::Vec3 InitialAngularVelocityRadPerSec{0.0f, 0.0f, 0.0f};
    bool Enabled = true;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Axes a RigidBody's body may not move or turn along (Bevy/Avian `LockedAxes`). Without it every axis is free. World
// axes; physics reads it when it builds the body.
struct LockedAxesComponent {
    bool LockTranslationX = false;
    bool LockTranslationY = false;
    bool LockTranslationZ = false;
    bool LockRotationX = false;
    bool LockRotationY = false;
    bool LockRotationZ = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Defined in engine/physics/src only: World gives a writable physics *RuntimeComponent to the caller passing one.
struct PhysicsWriteKey;

// The velocity physics gives a RigidBodyComponent's body each step (runtime only, never saved). Physics adds it to
// every rigid body; others read it and send a SetVelocityRequest to change it.
struct RigidBodyRuntimeComponent {
    using WriteKey = PhysicsWriteKey;
    using RuntimeOf = RigidBodyComponent;

    // World space.
    core::Vec3 LinearVelocityMps{0.0f, 0.0f, 0.0f};
    core::Vec3 AngularVelocityRadPerSec{0.0f, 0.0f, 0.0f};
    // Physics has made the entity's body. A body made again (its motion kind, sensor flag or layer changed, or the
    // world was restored by a Fast Restart) starts from the velocities above; only the first starts from
    // RigidBodyComponent's initial ones.
    bool HasBody = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ColliderComponent {
    ColliderShapeKind Shape = ColliderShapeKind::Box;
    core::Vec3 HalfExtents{0.5f, 0.5f, 0.5f};
    f32 Radius = 0.5f;
    f32 HalfHeight = 0.5f;
    core::Vec3 LocalOffset{0.0f, 0.0f, 0.0f};
    core::Quat LocalRotation{1.0f, 0.0f, 0.0f, 0.0f};
    SurfaceType Surface = SurfaceType::Default;
    f32 FrictionOverride = -1.0f;
    f32 RestitutionOverride = -1.0f;
    core::MeshPath MeshAssetPath;
    bool Enabled = true;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Makes the entity's collider a sensor (Bevy/Avian `Sensor`, a trigger volume): it blocks nothing and nothing pushes
// it. Each physics step finds the characters and bodies inside it (SensorRuntimeComponent) and writes a
// SensorEnteredMessage or SensorExitedMessage for each one that came in or went out. Static sensors and other sensors
// are never inside one.
struct SensorComponent {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// What is inside a sensor after the last physics step, sorted by entity (runtime only, never saved). Physics adds it
// to every sensor and alone writes it.
struct SensorRuntimeComponent {
    using WriteKey = PhysicsWriteKey;
    using RuntimeOf = SensorComponent;

    std::vector<world::EntityRef> Inside;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

}  // namespace plana::physics
