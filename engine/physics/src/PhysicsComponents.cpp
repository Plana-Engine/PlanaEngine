#include "plana/physics/PhysicsComponents.h"

#include <array>

#include "plana/physics/PhysicsTypes.h"
#include "plana/world/Components.h"

namespace plana::physics {

const core::TypeDescriptor& PhysicsLayerParams::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<PhysicsLayerParams>(
            "What bodies on one named physics layer collide with, and whether they are walls and floors"
        )
            .Field("CollidesWith", &PhysicsLayerParams::CollidesWith)
            .Describe("Layers bodies on this layer collide with; naming a pair on either side is enough")
            .Field("IsWall", &PhysicsLayerParams::IsWall)
            .Describe("Hides from AI sight, muffles sound, stops the camera arm and carries feet")
            .Build();
    return Descriptor;
}

PhysicsLayerMap<PhysicsLayerParams> PhysicsLayersTuningParams::MakeEnginePhysicsLayers() {
    PhysicsLayerMap<PhysicsLayerParams> Builtin;
    Builtin[DefaultPhysicsLayer] = {.CollidesWith = {DefaultPhysicsLayer}, .IsWall = true};
    Builtin[CharacterPhysicsLayer] = {.CollidesWith = {}};
    Builtin[DebrisPhysicsLayer] = {.CollidesWith = {DefaultPhysicsLayer, DebrisPhysicsLayer}};
    Builtin[RagdollPhysicsLayer] = {.CollidesWith = {DefaultPhysicsLayer, RagdollPhysicsLayer}};
    Builtin[HitboxPhysicsLayer] = {.CollidesWith = {}};
    return Builtin;
}

const core::TypeDescriptor& PhysicsLayersTuningParams::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<PhysicsLayersTuningParams>(
            "Named physics collision layers (up to 32) and their symmetric collision matrix"
        )
            .Field("Layers", &PhysicsLayersTuningParams::Layers)
            .KeepsUnnamedEntries()
            .Describe("Named collision layers and the layers each collides with")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& RigidBodyComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<RigidBodyComponent>("Jolt double-precision rigid body simulation component")
            .Requires<ColliderComponent, world::TransformComponent>()
            .MarkRootOnly()
            .MarkMovesEntity([](const RigidBodyComponent& Body) {
                return Body.MotionKind != BodyMotionKind::Static;
            })
            .Field("MotionKind", &RigidBodyComponent::MotionKind)
            .Describe("Static, Kinematic, or Dynamic simulation behavior")
            .Field("MassKg", &RigidBodyComponent::MassKg)
            .Describe("Body mass in kilograms")
            .AtLeast(0.05)
            .Step(0.1)
            .Field("LinearDampingPerSec", &RigidBodyComponent::LinearDampingPerSec)
            .Describe("Linear velocity damping factor")
            .Range(0.0, 1.0)
            .Step(0.01)
            .Field("AngularDampingPerSec", &RigidBodyComponent::AngularDampingPerSec)
            .Describe("Angular velocity damping factor")
            .Range(0.0, 1.0)
            .Step(0.01)
            .Field("GravityScale", &RigidBodyComponent::GravityScale)
            .Describe("Gravity multiplier (1.0 = normal, 0.0 = weightless)")
            .Field("AllowSleeping", &RigidBodyComponent::AllowSleeping)
            .Describe("Allow body to sleep when stationary")
            .Field("ContinuousCollisionDetection", &RigidBodyComponent::ContinuousCollisionDetection)
            .Describe("Enable LinearCast CCD to prevent high-speed tunneling")
            .Field("InitialLinearVelocityMps", &RigidBodyComponent::InitialLinearVelocityMps)
            .Describe(
                "World-space linear velocity [vx, vy, vz] in m/s a dynamic body starts with (its velocity after that "
                "is RigidBodyRuntime; change it with SetBodyVelocityRequest); at most 500 m/s"
            )
            .Field("InitialAngularVelocityRadPerSec", &RigidBodyComponent::InitialAngularVelocityRadPerSec)
            .Describe("World-space angular velocity [wx, wy, wz] in rad/s a dynamic body starts with; at most 47 rad/s")
            .Field("Enabled", &RigidBodyComponent::Enabled)
            .Describe("Whether this rigid body participates in physics simulation")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& LockedAxesComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<LockedAxesComponent>(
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
            "The velocity physics gives a rigid body each step (runtime only, added by physics)"
        )
            .Field("LinearVelocityMps", &RigidBodyRuntimeComponent::LinearVelocityMps)
            .Describe("World-space linear velocity [vx, vy, vz] in m/s")
            .Field("AngularVelocityRadPerSec", &RigidBodyRuntimeComponent::AngularVelocityRadPerSec)
            .Describe("World-space angular velocity [wx, wy, wz] in rad/s")
            .Field("HadBody", &RigidBodyRuntimeComponent::HadBody)
            .Describe("Physics has made the body: a body made again keeps these velocities")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& ColliderComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ColliderComponent>("Collision shape, physics layer, and SurfaceType material tag")
            .Requires<world::TransformComponent>()
            .MarkRootOnly()
            .Field("Shape", &ColliderComponent::Shape)
            .Describe("Geometric collision shape")
            .Field("Layer", &ColliderComponent::Layer)
            .Describe("Named collision layer from physics_layers tuning")
            .Field("HalfExtentsM", &ColliderComponent::HalfExtentsM)
            .Describe("Box unscaled half-extents [hx, hy, hz] (multiplied by Transform.Scale)")
            .AtLeast(0.0)
            .Step(0.01)
            .Field("RadiusM", &ColliderComponent::RadiusM)
            .Describe("Sphere, Capsule, or Cylinder radius in meters")
            .AtLeast(0.0)
            .Step(0.01)
            .Field("CylinderHalfHeightM", &ColliderComponent::CylinderHalfHeightM)
            .Describe("Capsule cylindrical segment half-height or Cylinder half-height in meters")
            .AtLeast(0.0)
            .Step(0.01)
            .Field("LocalOffsetM", &ColliderComponent::LocalOffsetM)
            .Describe("Shape center offset in local entity space")
            .Field("LocalRotation", &ColliderComponent::LocalRotation)
            .Describe("Shape orientation offset, degrees [pitch, yaw, roll]")
            .Field("Surface", &ColliderComponent::Surface)
            .Describe("Physical material SurfaceType shared with audio and VFX")
            .Field("OverrideFriction", &ColliderComponent::OverrideFriction)
            .Describe("Explicit friction (>= 0) or -1.0 to inherit from the surface_materials tuning")
            .AtLeast(-1.0)
            .Step(0.01)
            .Field("OverrideRestitution", &ColliderComponent::OverrideRestitution)
            .Describe("Explicit restitution [0..1] or -1.0 to inherit from the surface_materials tuning")
            .Range(-1.0, 1.0)
            .Step(0.01)
            .Field("MeshAssetPath", &ColliderComponent::MeshAssetPath)
            .Describe(
                "Mesh for ConvexHull or StaticTriangleMesh shapes: cooked mesh key or built-in "
                "engine://primitives/<shape>"
            )
            .Field("TerrainAssetPath", &ColliderComponent::TerrainAssetPath)
            .Describe(
                "Terrain for the Terrain shape, cooked from a .terrain.json; the entity's Terrain component draws it"
            )
            .Field("Enabled", &ColliderComponent::Enabled)
            .Describe("Enable collision shape")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& CollisionMessage::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<CollisionMessage>(
            "One contact of a physics step (a trigger overlap is a SensorEnteredMessage)"
        )
            .Field("EntityA", &CollisionMessage::EntityA)
            .Describe("Entity with the lower id")
            .Field("EntityB", &CollisionMessage::EntityB)
            .Describe("The other entity")
            .Field("ContactPoint", &CollisionMessage::ContactPoint)
            .Describe("World contact point")
            .Field("AToBNormal", &CollisionMessage::AToBNormal)
            .Describe("Normal from A to B")
            .Field("NormalImpulseNs", &CollisionMessage::NormalImpulseNs)
            .Describe("Estimated impulse along the normal")
            .Field("RelativeSpeedMps", &CollisionMessage::RelativeSpeedMps)
            .Describe("Speed of A relative to B at the contact")
            .Field("SurfaceA", &CollisionMessage::SurfaceA)
            .Describe("Surface of A")
            .Field("SurfaceB", &CollisionMessage::SurfaceB)
            .Describe("Surface of B")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& SensorComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<SensorComponent>(
            "Makes the collider a trigger volume: blocks nothing, reports what comes in and goes out"
        )
            .Requires<ColliderComponent>()
            .Field("DetectLayers", &SensorComponent::DetectLayers)
            .Describe(
                "Physics layers this sensor reports (empty = characters and moving non-sensor bodies on collidable "
                "layers)"
            )
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& SensorRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<SensorRuntimeComponent>("What is inside the sensor after the last step")
            .Field("Inside", &SensorRuntimeComponent::Inside)
            .Describe("Entities inside, sorted")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& SensorEnteredMessage::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<SensorEnteredMessage>("Something came into a sensor this step")
            .Field("Sensor", &SensorEnteredMessage::Sensor)
            .Describe("The sensor")
            .Field("Other", &SensorEnteredMessage::Other)
            .Describe("What came in")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& SensorExitedMessage::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<SensorExitedMessage>("Something left a sensor this step")
            .Field("Sensor", &SensorExitedMessage::Sensor)
            .Describe("The sensor")
            .Field("Other", &SensorExitedMessage::Other)
            .Describe("What went out")
            .Build();
    return Descriptor;
}

}  // namespace plana::physics
