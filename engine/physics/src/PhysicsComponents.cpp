#include "plana/physics/PhysicsComponents.h"

#include <array>

namespace plana::physics {

const core::TypeDescriptor& RigidBodyComponent::DescribeType() {
    static const std::array<core::EnumEntry, 3> MotionOptions = {{
        {.Name = "Static", .Value = static_cast<i64>(BodyMotionKind::Static)},
        {.Name = "Kinematic", .Value = static_cast<i64>(BodyMotionKind::Kinematic)},
        {.Name = "Dynamic", .Value = static_cast<i64>(BodyMotionKind::Dynamic)},
    }};

    static const std::array<core::EnumEntry, 8> LayerOptions = {{
        {.Name = "StaticWorld", .Value = static_cast<i64>(PhysicsLayer::StaticWorld)},
        {.Name = "DynamicProp", .Value = static_cast<i64>(PhysicsLayer::DynamicProp)},
        {.Name = "Character", .Value = static_cast<i64>(PhysicsLayer::Character)},
        {.Name = "VehicleChassis", .Value = static_cast<i64>(PhysicsLayer::VehicleChassis)},
        {.Name = "TriggerSensor", .Value = static_cast<i64>(PhysicsLayer::TriggerSensor)},
        {.Name = "Debris", .Value = static_cast<i64>(PhysicsLayer::Debris)},
        {.Name = "Ragdoll", .Value = static_cast<i64>(PhysicsLayer::Ragdoll)},
        {.Name = "Hitbox", .Value = static_cast<i64>(PhysicsLayer::Hitbox)},
    }};

    constexpr core::FieldFlags ReplicatedDefault = core::FieldFlags::Default | core::FieldFlags::Replicated;

    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<RigidBodyComponent>("RigidBody", "Jolt double-precision rigid body simulation component")
            .EnumField(
                "MotionKind",
                &RigidBodyComponent::MotionKind,
                MotionOptions,
                ReplicatedDefault,
                "Static, Kinematic, or Dynamic simulation behavior"
            )
            .EnumField(
                "Layer",
                &RigidBodyComponent::Layer,
                LayerOptions,
                ReplicatedDefault,
                "Collision filtering layer"
            )
            .Field(
                "MassKg",
                &RigidBodyComponent::MassKg,
                core::FieldFlags::Default,
                "Body mass in kilograms (> 0 for Dynamic bodies)"
            )
            .AtLeast(0.0)
            .Step(0.1)
            .Field(
                "LinearDamping",
                &RigidBodyComponent::LinearDamping,
                core::FieldFlags::Default,
                "Linear velocity damping factor"
            )
            .Range(0.0, 1.0)
            .Step(0.01)
            .Field(
                "AngularDamping",
                &RigidBodyComponent::AngularDamping,
                core::FieldFlags::Default,
                "Angular velocity damping factor"
            )
            .Range(0.0, 1.0)
            .Step(0.01)
            .Field(
                "GravityFactor",
                &RigidBodyComponent::GravityFactor,
                core::FieldFlags::Default,
                "Gravity multiplier (1.0 = normal, 0.0 = weightless)"
            )
            .Field(
                "AllowSleeping",
                &RigidBodyComponent::AllowSleeping,
                core::FieldFlags::Default,
                "Allow body to sleep when stationary"
            )
            .Field(
                "ContinuousCollisionDetection",
                &RigidBodyComponent::ContinuousCollisionDetection,
                core::FieldFlags::Default,
                "Enable LinearCast CCD to prevent high-speed tunneling"
            )
            .Field(
                "LockRotationX",
                &RigidBodyComponent::LockRotationX,
                core::FieldFlags::Default,
                "Lock X-axis rotation degree of freedom"
            )
            .Field(
                "LockRotationY",
                &RigidBodyComponent::LockRotationY,
                core::FieldFlags::Default,
                "Lock Y-axis rotation degree of freedom"
            )
            .Field(
                "LockRotationZ",
                &RigidBodyComponent::LockRotationZ,
                core::FieldFlags::Default,
                "Lock Z-axis rotation degree of freedom"
            )
            .Field(
                "LinearVelocity",
                &RigidBodyComponent::LinearVelocity,
                ReplicatedDefault,
                "World-space linear velocity [vx, vy, vz] in m/s. Dynamic: initial/commanded velocity. Kinematic: read "
                "back "
                "from Jolt only (move a kinematic body with KinematicMotion or its Transform)"
            )
            .Field(
                "AngularVelocityRad",
                &RigidBodyComponent::AngularVelocityRad,
                ReplicatedDefault,
                "World-space angular velocity [wx, wy, wz] in rad/s. Dynamic: initial/commanded velocity. Kinematic: "
                "read "
                "back from Jolt only (rotate a kinematic body with KinematicMotion or its Transform)"
            )
            .Field(
                "Enabled",
                &RigidBodyComponent::Enabled,
                ReplicatedDefault,
                "Whether this rigid body participates in physics simulation"
            )
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& ColliderComponent::DescribeType() {
    static const std::array<core::EnumEntry, 6> ShapeOptions = {{
        {.Name = "Box", .Value = static_cast<i64>(ColliderShapeKind::Box)},
        {.Name = "Sphere", .Value = static_cast<i64>(ColliderShapeKind::Sphere)},
        {.Name = "Capsule", .Value = static_cast<i64>(ColliderShapeKind::Capsule)},
        {.Name = "Cylinder", .Value = static_cast<i64>(ColliderShapeKind::Cylinder)},
        {.Name = "ConvexHull", .Value = static_cast<i64>(ColliderShapeKind::ConvexHull)},
        {.Name = "StaticTriangleMesh", .Value = static_cast<i64>(ColliderShapeKind::StaticTriangleMesh)},
    }};

    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ColliderComponent>(
            "Collider",
            "Collision shape, SurfaceType material tag, and trigger sensor settings"
        )
            .EnumField(
                "Shape",
                &ColliderComponent::Shape,
                ShapeOptions,
                core::FieldFlags::Default,
                "Geometric collision shape"
            )
            .Field(
                "HalfExtents",
                &ColliderComponent::HalfExtents,
                core::FieldFlags::Default,
                "Box unscaled half-extents [hx, hy, hz] (multiplied by Transform.Scale)"
            )
            .AtLeast(0.0)
            .Step(0.01)
            .Field(
                "Radius",
                &ColliderComponent::Radius,
                core::FieldFlags::Default,
                "Sphere, Capsule, or Cylinder radius in meters"
            )
            .AtLeast(0.0)
            .Step(0.01)
            .Field(
                "HalfHeight",
                &ColliderComponent::HalfHeight,
                core::FieldFlags::Default,
                "Capsule cylindrical segment half-height or Cylinder half-height in meters"
            )
            .AtLeast(0.0)
            .Step(0.01)
            .Field(
                "LocalOffset",
                &ColliderComponent::LocalOffset,
                core::FieldFlags::Default,
                "Shape center offset in local entity space"
            )
            .Field(
                "LocalRotation",
                &ColliderComponent::LocalRotation,
                core::FieldFlags::Default,
                "Shape orientation offset [w, x, y, z]"
            )
            .EnumField(
                "Surface",
                &ColliderComponent::Surface,
                GetSurfaceTypeEnumEntries(),
                core::FieldFlags::Default,
                "Physical material SurfaceType shared with audio and VFX"
            )
            .Field(
                "FrictionOverride",
                &ColliderComponent::FrictionOverride,
                core::FieldFlags::Default,
                "Explicit friction (>= 0) or -1.0 to inherit from SurfaceMaterialTable"
            )
            .AtLeast(-1.0)
            .Step(0.01)
            .Field(
                "RestitutionOverride",
                &ColliderComponent::RestitutionOverride,
                core::FieldFlags::Default,
                "Explicit restitution [0..1] or -1.0 to inherit from SurfaceMaterialTable"
            )
            .Range(-1.0, 1.0)
            .Step(0.01)
            .Field(
                "IsTrigger",
                &ColliderComponent::IsTrigger,
                core::FieldFlags::Default,
                "Non-blocking overlap sensor volume"
            )
            .Field(
                "MeshAssetPath",
                &ColliderComponent::MeshAssetPath,
                core::FieldFlags::Default,
                "Mesh for ConvexHull or StaticTriangleMesh shapes: cooked mesh key or built-in "
                "engine://primitives/<shape>"
            )
            .Field("Enabled", &ColliderComponent::Enabled, core::FieldFlags::Default, "Enable collision shape")
            .Build();
    return Descriptor;
}

}  // namespace plana::physics
