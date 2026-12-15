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
            .EnumField("MotionKind", &RigidBodyComponent::MotionKind)
            .Describe("Static, Kinematic, or Dynamic simulation behavior")
            .EnumField("Layer", &RigidBodyComponent::Layer)
            .Describe("Collision filtering layer")
            .Field("MassKg", &RigidBodyComponent::MassKg)
            .Describe("Body mass in kilograms")
            .AtLeast(0.05)
            .Step(0.1)
            .Field("LinearDamping", &RigidBodyComponent::LinearDamping)
            .Describe("Linear velocity damping factor")
            .Range(0.0, 1.0)
            .Step(0.01)
            .Field("AngularDamping", &RigidBodyComponent::AngularDamping)
            .Describe("Angular velocity damping factor")
            .Range(0.0, 1.0)
            .Step(0.01)
            .Field("GravityFactor", &RigidBodyComponent::GravityFactor)
            .Describe("Gravity multiplier (1.0 = normal, 0.0 = weightless)")
            .Field("AllowSleeping", &RigidBodyComponent::AllowSleeping)
            .Describe("Allow body to sleep when stationary")
            .Field("ContinuousCollisionDetection", &RigidBodyComponent::ContinuousCollisionDetection)
            .Describe("Enable LinearCast CCD to prevent high-speed tunneling")
            .Field("InitialLinearVelocityMps", &RigidBodyComponent::InitialLinearVelocityMps)
            .Describe(
                "World-space linear velocity [vx, vy, vz] in m/s a dynamic body starts with (its velocity after that "
                "is "
                "RigidBodyRuntime; change it with SetVelocityRequest)"
            )
            .Field("InitialAngularVelocityRadPerSec", &RigidBodyComponent::InitialAngularVelocityRadPerSec)
            .Describe("World-space angular velocity [wx, wy, wz] in rad/s a dynamic body starts with")
            .Field("Enabled", &RigidBodyComponent::Enabled)
            .Describe("Whether this rigid body participates in physics simulation")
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
            .Field("LockTranslationX", &LockedAxesComponent::LockTranslationX)
            .Describe("Keep the body from moving along world X")
            .Field("LockTranslationY", &LockedAxesComponent::LockTranslationY)
            .Describe("Keep the body from moving along world Y")
            .Field("LockTranslationZ", &LockedAxesComponent::LockTranslationZ)
            .Describe("Keep the body from moving along world Z")
            .Field("LockRotationX", &LockedAxesComponent::LockRotationX)
            .Describe("Keep the body from turning about world X")
            .Field("LockRotationY", &LockedAxesComponent::LockRotationY)
            .Describe("Keep the body from turning about world Y")
            .Field("LockRotationZ", &LockedAxesComponent::LockRotationZ)
            .Describe("Keep the body from turning about world Z")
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
            .Field("LinearVelocityMps", &RigidBodyRuntimeComponent::LinearVelocityMps)
            .Describe("World-space linear velocity [vx, vy, vz] in m/s")
            .Field("AngularVelocityRadPerSec", &RigidBodyRuntimeComponent::AngularVelocityRadPerSec)
            .Describe("World-space angular velocity [wx, wy, wz] in rad/s")
            .Field("HasBody", &RigidBodyRuntimeComponent::HasBody)
            .Describe("Physics has made the body: a body made again keeps these velocities")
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
            .EnumField("Shape", &ColliderComponent::Shape)
            .Describe("Geometric collision shape")
            .Field("HalfExtents", &ColliderComponent::HalfExtents)
            .Describe("Box unscaled half-extents [hx, hy, hz] (multiplied by Transform.Scale)")
            .AtLeast(0.0)
            .Step(0.01)
            .Field("Radius", &ColliderComponent::Radius)
            .Describe("Sphere, Capsule, or Cylinder radius in meters")
            .AtLeast(0.0)
            .Step(0.01)
            .Field("HalfHeight", &ColliderComponent::HalfHeight)
            .Describe("Capsule cylindrical segment half-height or Cylinder half-height in meters")
            .AtLeast(0.0)
            .Step(0.01)
            .Field("LocalOffset", &ColliderComponent::LocalOffset)
            .Describe("Shape center offset in local entity space")
            .Field("LocalRotation", &ColliderComponent::LocalRotation)
            .Describe("Shape orientation offset, degrees [pitch, yaw, roll]")
            .EnumField("Surface", &ColliderComponent::Surface)
            .Describe("Physical material SurfaceType shared with audio and VFX")
            .Field("FrictionOverride", &ColliderComponent::FrictionOverride)
            .Describe("Explicit friction (>= 0) or -1.0 to inherit from the surface_materials tuning")
            .AtLeast(-1.0)
            .Step(0.01)
            .Field("RestitutionOverride", &ColliderComponent::RestitutionOverride)
            .Describe("Explicit restitution [0..1] or -1.0 to inherit from the surface_materials tuning")
            .Range(-1.0, 1.0)
            .Step(0.01)
            .Field("MeshAssetPath", &ColliderComponent::MeshAssetPath)
            .Describe(
                "Mesh for ConvexHull or StaticTriangleMesh shapes: cooked mesh key or built-in "
                "engine://primitives/<shape>"
            )
            .Field("Enabled", &ColliderComponent::Enabled)
            .Describe("Enable collision shape")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& CollisionMessage::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<CollisionMessage>("CollisionMessage", "One contact or trigger overlap of a physics step")
            .Field("EntityA", &CollisionMessage::EntityA)
            .Describe("Entity with the lower id")
            .Field("EntityB", &CollisionMessage::EntityB)
            .Describe("The other entity")
            .Field("ContactPoint", &CollisionMessage::ContactPoint)
            .Describe("World contact point")
            .Field("WorldNormal", &CollisionMessage::WorldNormal)
            .Describe("Normal from A to B")
            .Field("NormalImpulseNs", &CollisionMessage::NormalImpulseNs)
            .Describe("Estimated impulse along the normal")
            .Field("RelativeSpeedMps", &CollisionMessage::RelativeSpeedMps)
            .Describe("Speed of A relative to B at the contact")
            .EnumField("SurfaceA", &CollisionMessage::SurfaceA)
            .Describe("Surface of A")
            .EnumField("SurfaceB", &CollisionMessage::SurfaceB)
            .Describe("Surface of B")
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
            .Field("Inside", &SensorRuntimeComponent::Inside)
            .Describe("Entities inside, sorted")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& SensorEnteredMessage::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<SensorEnteredMessage>("SensorEnteredMessage", "Something came into a sensor this step")
            .Field("Sensor", &SensorEnteredMessage::Sensor)
            .Describe("The sensor")
            .Field("Other", &SensorEnteredMessage::Other)
            .Describe("What came in")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& SensorExitedMessage::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<SensorExitedMessage>("SensorExitedMessage", "Something left a sensor this step")
            .Field("Sensor", &SensorExitedMessage::Sensor)
            .Describe("The sensor")
            .Field("Other", &SensorExitedMessage::Other)
            .Describe("What went out")
            .Build();
    return Descriptor;
}

}  // namespace plana::physics
