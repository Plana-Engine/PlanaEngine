#pragma once

#include <array>
#include <type_traits>

#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/physics/SurfaceType.h"
#include "plana/world/Entity.h"
#include "plana/world/EntityRef.h"

namespace plana::physics {

enum class PhysicsLayer : u8 {
    StaticWorld = 0,
    DynamicProp = 1,
    Character = 2,
    TriggerSensor = 3,
    Debris = 4,
    Ragdoll = 5,
    Hitbox = 6,
    Count = 7,
};

[[nodiscard]] constexpr u32 LayerBit(PhysicsLayer Layer) noexcept {
    return 1u << static_cast<u8>(Layer);
}

inline constexpr u32 AllPhysicsLayersMask = 0xFFFFFFFFu;

enum class BodyMotionKind : u8 {
    Static = 0,
    Kinematic = 1,
    Dynamic = 2,
};

enum class ColliderShapeKind : u8 {
    Box = 0,
    Sphere = 1,
    Capsule = 2,
    Cylinder = 3,
    ConvexHull = 4,
    StaticTriangleMesh = 5,
};

struct RaycastQuery {
    core::WorldPosition64 Origin{};
    core::Vec3 Direction{0.0f, -1.0f, 0.0f};
    f64 MaxDistance = 1000.0;
    u32 LayerMask = AllPhysicsLayersMask;
    bool IgnoreTriggers = true;
    world::EntityId IgnoreEntity1{};
    world::EntityId IgnoreEntity2{};
};

struct RaycastHit {
    bool Hit = false;
    core::WorldPosition64 Position{};
    core::Vec3 Normal{0.0f, 1.0f, 0.0f};
    f64 Distance = 0.0;
    f64 Fraction = 1.0;
    world::EntityId Entity{};
    SurfaceType Surface = SurfaceType::Default;
    PhysicsLayer Layer = PhysicsLayer::StaticWorld;
    bool IsTrigger = false;
};

struct SphereSweepQuery {
    core::WorldPosition64 Start{};
    core::WorldPosition64 End{};
    f32 Radius = 0.25f;
    u32 LayerMask = AllPhysicsLayersMask;
    bool IgnoreTriggers = true;
    world::EntityId IgnoreEntity1{};
    world::EntityId IgnoreEntity2{};
};

struct CapsuleSweepQuery {
    core::WorldPosition64 Start{};
    core::WorldPosition64 End{};
    core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
    f32 HalfHeight = 0.55f;
    f32 Radius = 0.35f;
    u32 LayerMask = AllPhysicsLayersMask;
    bool IgnoreTriggers = true;
    world::EntityId IgnoreEntity1{};
    world::EntityId IgnoreEntity2{};
};

struct SweepHit {
    bool Hit = false;
    core::WorldPosition64 CentroidAtHit{};
    core::WorldPosition64 ContactPoint{};
    core::Vec3 Normal{0.0f, 1.0f, 0.0f};
    f64 Fraction = 1.0;
    world::EntityId Entity{};
    SurfaceType Surface = SurfaceType::Default;
    PhysicsLayer Layer = PhysicsLayer::StaticWorld;
};

struct CollisionMessage {
    using IsMessage = std::true_type;

    world::EntityRef EntityA{};
    world::EntityRef EntityB{};
    core::WorldPosition64 ContactPoint{};
    core::Vec3 WorldNormal{0.0f, 1.0f, 0.0f};
    f32 NormalImpulseNs = 0.0f;
    f32 RelativeSpeedMps = 0.0f;
    SurfaceType SurfaceA = SurfaceType::Default;
    SurfaceType SurfaceB = SurfaceType::Default;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ContactSide {
    world::EntityId Mine{};
    world::EntityId Other{};
    core::Vec3 NormalToOther{0.0f, 1.0f, 0.0f};
};

template <typename SourceType>
[[nodiscard]] std::array<ContactSide, 2> SidesOf(const SourceType& SourceWorld, const CollisionMessage& Contact) {
    const world::EntityId EntityA = SourceWorld.Resolve(Contact.EntityA);
    const world::EntityId EntityB = SourceWorld.Resolve(Contact.EntityB);
    return {{
        {.Mine = EntityA, .Other = EntityB, .NormalToOther = Contact.WorldNormal},
        {.Mine = EntityB, .Other = EntityA, .NormalToOther = -Contact.WorldNormal},
    }};
}

struct SensorEnteredMessage {
    using IsMessage = std::true_type;

    world::EntityRef Sensor{};
    world::EntityRef Other{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct SensorExitedMessage {
    using IsMessage = std::true_type;

    world::EntityRef Sensor{};
    world::EntityRef Other{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct PhysicsWorldConfig {
    core::Vec3 Gravity{0.0f, -9.81f, 0.0f};
    // Rigid bodies Jolt allocates up front; the broad phase keeps twice as many body pairs.
    u32 MaxBodies = 16384;
    u32 MaxContactConstraints = 16384;
    u32 TemporaryAllocatorBytes = 16u * 1024u * 1024u;
    u32 VelocitySteps = 10;
    u32 PositionSteps = 2;
    bool Deterministic = true;
};

}  // namespace plana::physics
