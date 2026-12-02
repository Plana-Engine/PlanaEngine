#pragma once

#include <string>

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
    bool LockRotationX = false;
    bool LockRotationY = false;
    bool LockRotationZ = false;
    // Dynamic: initial / commanded velocity. Kinematic: Jolt read-back only; KinematicMotionComponent (or a
    // Transform write) is the single way to move a kinematic body.
    core::Vec3 LinearVelocity{0.0f, 0.0f, 0.0f};
    core::Vec3 AngularVelocityRad{0.0f, 0.0f, 0.0f};
    bool Enabled = true;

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
    bool IsTrigger = false;
    std::string MeshAssetPath;
    bool Enabled = true;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

}  // namespace plana::physics
