#include "plana/physics/PhysicsComponents.h"

#include <array>

namespace plana::physics {

const core::TypeDescriptor& RigidBodyComponent::DescribeType() {
    constexpr core::FieldFlags ReplicatedDefault = core::FieldFlags::Default | core::FieldFlags::Replicated;

    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<RigidBodyComponent>("RigidBody", "Jolt double-precision rigid body simulation component")
            .MarkRootOnly()
            .EnumField(
                "MotionKind",
                &RigidBodyComponent::MotionKind,
                ReplicatedDefault,
                "Static, Kinematic, or Dynamic simulation behavior"
            )
            .EnumField("Layer", &RigidBodyComponent::Layer, ReplicatedDefault, "Collision filtering layer")
            .Field("MassKg", &RigidBodyComponent::MassKg, core::FieldFlags::Default, "Body mass in kilograms")
            .AtLeast(0.05)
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
                "InitialLinearVelocityMps",
                &RigidBodyComponent::InitialLinearVelocityMps,
                core::FieldFlags::Default,
                "World-space linear velocity [vx, vy, vz] in m/s a dynamic body starts with (its velocity after that "
                "is "
                "RigidBodyRuntime; change it with SetVelocityRequest)"
            )
            .Field(
                "InitialAngularVelocityRad",
                &RigidBodyComponent::InitialAngularVelocityRad,
                core::FieldFlags::Default,
                "World-space angular velocity [wx, wy, wz] in rad/s a dynamic body starts with"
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

const core::TypeDescriptor& RigidBodyRuntimeComponent::DescribeType() {
    constexpr core::FieldFlags TelemetryFlags = core::FieldFlags::Inspectable;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<RigidBodyRuntimeComponent>(
            "RigidBodyRuntime",
            "The velocity physics gives a rigid body each step (runtime only, added by physics)"
        )
            .MarkRuntimeOnly()
            .Field(
                "LinearVelocityMps",
                &RigidBodyRuntimeComponent::LinearVelocityMps,
                TelemetryFlags,
                "World-space linear velocity [vx, vy, vz] in m/s"
            )
            .Field(
                "AngularVelocityRad",
                &RigidBodyRuntimeComponent::AngularVelocityRad,
                TelemetryFlags,
                "World-space angular velocity [wx, wy, wz] in rad/s"
            )
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& ColliderComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ColliderComponent>(
            "Collider",
            "Collision shape, SurfaceType material tag, and trigger sensor settings"
        )
            .MarkRootOnly()
            .EnumField("Shape", &ColliderComponent::Shape, core::FieldFlags::Default, "Geometric collision shape")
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
