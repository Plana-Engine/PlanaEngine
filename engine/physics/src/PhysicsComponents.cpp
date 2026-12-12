#include "plana/physics/PhysicsComponents.h"

#include <array>

#include "plana/physics/PhysicsTypes.h"
#include "plana/world/Components.h"

namespace plana::physics {

const core::TypeDescriptor& RigidBodyComponent::DescribeType() {
    constexpr core::FieldFlags ReplicatedDefault = core::FieldFlags::Default | core::FieldFlags::Replicated;

    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<RigidBodyComponent>("RigidBody", "Jolt double-precision rigid body simulation component")
            .Requires<ColliderComponent, world::TransformComponent>()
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
                "InitialLinearVelocityMps",
                &RigidBodyComponent::InitialLinearVelocityMps,
                core::FieldFlags::Default,
                "World-space linear velocity [vx, vy, vz] in m/s a dynamic body starts with (its velocity after that "
                "is "
                "RigidBodyRuntime; change it with SetVelocityRequest)"
            )
            .Field(
                "InitialAngularVelocityRadPerSec",
                &RigidBodyComponent::InitialAngularVelocityRadPerSec,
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

const core::TypeDescriptor& LockedAxesComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<LockedAxesComponent>(
            "LockedAxes",
            "Axes a RigidBody's body may not move or turn along (without it every axis is free)"
        )
            .Requires<RigidBodyComponent>()
            .Field(
                "LockTranslationX",
                &LockedAxesComponent::LockTranslationX,
                core::FieldFlags::Default,
                "Keep the body from moving along world X"
            )
            .Field(
                "LockTranslationY",
                &LockedAxesComponent::LockTranslationY,
                core::FieldFlags::Default,
                "Keep the body from moving along world Y"
            )
            .Field(
                "LockTranslationZ",
                &LockedAxesComponent::LockTranslationZ,
                core::FieldFlags::Default,
                "Keep the body from moving along world Z"
            )
            .Field(
                "LockRotationX",
                &LockedAxesComponent::LockRotationX,
                core::FieldFlags::Default,
                "Keep the body from turning about world X"
            )
            .Field(
                "LockRotationY",
                &LockedAxesComponent::LockRotationY,
                core::FieldFlags::Default,
                "Keep the body from turning about world Y"
            )
            .Field(
                "LockRotationZ",
                &LockedAxesComponent::LockRotationZ,
                core::FieldFlags::Default,
                "Keep the body from turning about world Z"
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
                "AngularVelocityRadPerSec",
                &RigidBodyRuntimeComponent::AngularVelocityRadPerSec,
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
            .Requires<world::TransformComponent>()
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
                "Explicit friction (>= 0) or -1.0 to inherit from the surface_materials tuning"
            )
            .AtLeast(-1.0)
            .Step(0.01)
            .Field(
                "RestitutionOverride",
                &ColliderComponent::RestitutionOverride,
                core::FieldFlags::Default,
                "Explicit restitution [0..1] or -1.0 to inherit from the surface_materials tuning"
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

const core::TypeDescriptor& CollisionMessage::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<CollisionMessage>("CollisionMessage", "One contact or trigger overlap of a physics step")
            .Field("EntityA", &CollisionMessage::EntityA, core::FieldFlags::Default, "Entity with the lower id")
            .Field("EntityB", &CollisionMessage::EntityB, core::FieldFlags::Default, "The other entity")
            .Field("ContactPoint", &CollisionMessage::ContactPoint, core::FieldFlags::Default, "World contact point")
            .Field("WorldNormal", &CollisionMessage::WorldNormal, core::FieldFlags::Default, "Normal from A to B")
            .Field(
                "NormalImpulseNs",
                &CollisionMessage::NormalImpulseNs,
                core::FieldFlags::Default,
                "Estimated impulse along the normal"
            )
            .Field(
                "RelativeSpeedMps",
                &CollisionMessage::RelativeSpeedMps,
                core::FieldFlags::Default,
                "Speed of A relative to B at the contact"
            )
            .EnumField("SurfaceA", &CollisionMessage::SurfaceA, core::FieldFlags::Default, "Surface of A")
            .EnumField("SurfaceB", &CollisionMessage::SurfaceB, core::FieldFlags::Default, "Surface of B")
            .Field(
                "IsTriggerOverlap",
                &CollisionMessage::IsTriggerOverlap,
                core::FieldFlags::Default,
                "A trigger sensor overlap, not a solid contact"
            )
            .Build();
    return Descriptor;
}

}  // namespace plana::physics
