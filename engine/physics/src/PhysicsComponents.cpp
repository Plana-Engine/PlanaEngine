#include "plana/physics/PhysicsComponents.h"

#include <array>

#include "plana/physics/PhysicsTypes.h"
#include "plana/world/Components.h"

namespace plana::physics {

const core::TypeDescriptor& RigidBodyComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<RigidBodyComponent>("RigidBody", "Jolt double-precision rigid body simulation component")
            .Requires<ColliderComponent, world::TransformComponent>()
            .MarkRootOnly()
            .EnumField(
                "MotionKind",
                &RigidBodyComponent::MotionKind,
                core::FieldFlags::None,
                "Static, Kinematic, or Dynamic simulation behavior"
            )
            .EnumField("Layer", &RigidBodyComponent::Layer, core::FieldFlags::None, "Collision filtering layer")
            .Field("MassKg", &RigidBodyComponent::MassKg, core::FieldFlags::None, "Body mass in kilograms")
            .AtLeast(0.05)
            .Step(0.1)
            .Field(
                "LinearDamping",
                &RigidBodyComponent::LinearDamping,
                core::FieldFlags::None,
                "Linear velocity damping factor"
            )
            .Range(0.0, 1.0)
            .Step(0.01)
            .Field(
                "AngularDamping",
                &RigidBodyComponent::AngularDamping,
                core::FieldFlags::None,
                "Angular velocity damping factor"
            )
            .Range(0.0, 1.0)
            .Step(0.01)
            .Field(
                "GravityFactor",
                &RigidBodyComponent::GravityFactor,
                core::FieldFlags::None,
                "Gravity multiplier (1.0 = normal, 0.0 = weightless)"
            )
            .Field(
                "AllowSleeping",
                &RigidBodyComponent::AllowSleeping,
                core::FieldFlags::None,
                "Allow body to sleep when stationary"
            )
            .Field(
                "ContinuousCollisionDetection",
                &RigidBodyComponent::ContinuousCollisionDetection,
                core::FieldFlags::None,
                "Enable LinearCast CCD to prevent high-speed tunneling"
            )
            .Field(
                "InitialLinearVelocityMps",
                &RigidBodyComponent::InitialLinearVelocityMps,
                core::FieldFlags::None,
                "World-space linear velocity [vx, vy, vz] in m/s a dynamic body starts with (its velocity after that "
                "is "
                "RigidBodyRuntime; change it with SetVelocityRequest)"
            )
            .Field(
                "InitialAngularVelocityRadPerSec",
                &RigidBodyComponent::InitialAngularVelocityRadPerSec,
                core::FieldFlags::None,
                "World-space angular velocity [wx, wy, wz] in rad/s a dynamic body starts with"
            )
            .Field(
                "Enabled",
                &RigidBodyComponent::Enabled,
                core::FieldFlags::None,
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
                core::FieldFlags::None,
                "Keep the body from moving along world X"
            )
            .Field(
                "LockTranslationY",
                &LockedAxesComponent::LockTranslationY,
                core::FieldFlags::None,
                "Keep the body from moving along world Y"
            )
            .Field(
                "LockTranslationZ",
                &LockedAxesComponent::LockTranslationZ,
                core::FieldFlags::None,
                "Keep the body from moving along world Z"
            )
            .Field(
                "LockRotationX",
                &LockedAxesComponent::LockRotationX,
                core::FieldFlags::None,
                "Keep the body from turning about world X"
            )
            .Field(
                "LockRotationY",
                &LockedAxesComponent::LockRotationY,
                core::FieldFlags::None,
                "Keep the body from turning about world Y"
            )
            .Field(
                "LockRotationZ",
                &LockedAxesComponent::LockRotationZ,
                core::FieldFlags::None,
                "Keep the body from turning about world Z"
            )
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& RigidBodyRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<RigidBodyRuntimeComponent>(
            "RigidBodyRuntime",
            "The velocity physics gives a rigid body each step (runtime only, added by physics)"
        )
            .MarkRuntimeOnly()
            .Field(
                "LinearVelocityMps",
                &RigidBodyRuntimeComponent::LinearVelocityMps,
                core::FieldFlags::None,
                "World-space linear velocity [vx, vy, vz] in m/s"
            )
            .Field(
                "AngularVelocityRadPerSec",
                &RigidBodyRuntimeComponent::AngularVelocityRadPerSec,
                core::FieldFlags::None,
                "World-space angular velocity [wx, wy, wz] in rad/s"
            )
            .Field(
                "HasBody",
                &RigidBodyRuntimeComponent::HasBody,
                core::FieldFlags::None,
                "Physics has made the body: a body made again keeps these velocities"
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
            .EnumField("Shape", &ColliderComponent::Shape, core::FieldFlags::None, "Geometric collision shape")
            .Field(
                "HalfExtents",
                &ColliderComponent::HalfExtents,
                core::FieldFlags::None,
                "Box unscaled half-extents [hx, hy, hz] (multiplied by Transform.Scale)"
            )
            .AtLeast(0.0)
            .Step(0.01)
            .Field(
                "Radius",
                &ColliderComponent::Radius,
                core::FieldFlags::None,
                "Sphere, Capsule, or Cylinder radius in meters"
            )
            .AtLeast(0.0)
            .Step(0.01)
            .Field(
                "HalfHeight",
                &ColliderComponent::HalfHeight,
                core::FieldFlags::None,
                "Capsule cylindrical segment half-height or Cylinder half-height in meters"
            )
            .AtLeast(0.0)
            .Step(0.01)
            .Field(
                "LocalOffset",
                &ColliderComponent::LocalOffset,
                core::FieldFlags::None,
                "Shape center offset in local entity space"
            )
            .Field(
                "LocalRotation",
                &ColliderComponent::LocalRotation,
                core::FieldFlags::None,
                "Shape orientation offset, degrees [pitch, yaw, roll]"
            )
            .EnumField(
                "Surface",
                &ColliderComponent::Surface,
                core::FieldFlags::None,
                "Physical material SurfaceType shared with audio and VFX"
            )
            .Field(
                "FrictionOverride",
                &ColliderComponent::FrictionOverride,
                core::FieldFlags::None,
                "Explicit friction (>= 0) or -1.0 to inherit from the surface_materials tuning"
            )
            .AtLeast(-1.0)
            .Step(0.01)
            .Field(
                "RestitutionOverride",
                &ColliderComponent::RestitutionOverride,
                core::FieldFlags::None,
                "Explicit restitution [0..1] or -1.0 to inherit from the surface_materials tuning"
            )
            .Range(-1.0, 1.0)
            .Step(0.01)
            .Field(
                "MeshAssetPath",
                &ColliderComponent::MeshAssetPath,
                core::FieldFlags::None,
                "Mesh for ConvexHull or StaticTriangleMesh shapes: cooked mesh key or built-in "
                "engine://primitives/<shape>"
            )
            .Field("Enabled", &ColliderComponent::Enabled, core::FieldFlags::None, "Enable collision shape")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& CollisionMessage::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<CollisionMessage>("CollisionMessage", "One contact or trigger overlap of a physics step")
            .Field("EntityA", &CollisionMessage::EntityA, core::FieldFlags::None, "Entity with the lower id")
            .Field("EntityB", &CollisionMessage::EntityB, core::FieldFlags::None, "The other entity")
            .Field("ContactPoint", &CollisionMessage::ContactPoint, core::FieldFlags::None, "World contact point")
            .Field("WorldNormal", &CollisionMessage::WorldNormal, core::FieldFlags::None, "Normal from A to B")
            .Field(
                "NormalImpulseNs",
                &CollisionMessage::NormalImpulseNs,
                core::FieldFlags::None,
                "Estimated impulse along the normal"
            )
            .Field(
                "RelativeSpeedMps",
                &CollisionMessage::RelativeSpeedMps,
                core::FieldFlags::None,
                "Speed of A relative to B at the contact"
            )
            .EnumField("SurfaceA", &CollisionMessage::SurfaceA, core::FieldFlags::None, "Surface of A")
            .EnumField("SurfaceB", &CollisionMessage::SurfaceB, core::FieldFlags::None, "Surface of B")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& SensorComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<SensorComponent>(
            "Sensor",
            "Makes the collider a trigger volume: blocks nothing, reports what comes in and goes out"
        )
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& SensorRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<SensorRuntimeComponent>("SensorRuntime", "What is inside the sensor after the last step")
            .MarkRuntimeOnly()
            .Field("Inside", &SensorRuntimeComponent::Inside, core::FieldFlags::None, "Entities inside, sorted")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& SensorEnteredMessage::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<SensorEnteredMessage>("SensorEnteredMessage", "Something came into a sensor this step")
            .Field("Sensor", &SensorEnteredMessage::Sensor, core::FieldFlags::None, "The sensor")
            .Field("Other", &SensorEnteredMessage::Other, core::FieldFlags::None, "What came in")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& SensorExitedMessage::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<SensorExitedMessage>("SensorExitedMessage", "Something left a sensor this step")
            .Field("Sensor", &SensorExitedMessage::Sensor, core::FieldFlags::None, "The sensor")
            .Field("Other", &SensorExitedMessage::Other, core::FieldFlags::None, "What went out")
            .Build();
    return Descriptor;
}

}  // namespace plana::physics
