#pragma once

#include <array>
#include <initializer_list>
#include <span>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <vector>

#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/physics/SurfaceType.h"
#include "plana/world/Entity.h"
#include "plana/world/EntityRef.h"

namespace plana::physics {

inline constexpr core::StringId DefaultPhysicsLayer = "default"_id;
inline constexpr core::StringId CharacterPhysicsLayer = "character"_id;
inline constexpr core::StringId DebrisPhysicsLayer = "debris"_id;
inline constexpr core::StringId RagdollPhysicsLayer = "ragdoll"_id;
inline constexpr core::StringId HitboxPhysicsLayer = "hitbox"_id;

inline constexpr usize MaxPhysicsLayers = 32;
inline constexpr u32 AllPhysicsLayersMask = 0xFFFFFFFFu;

template <typename ValueType>
using PhysicsLayerMap = std::unordered_map<core::StringId, ValueType, core::StringIdHasher>;

struct PhysicsLayerParams {
    std::vector<core::StringId> CollidesWith;

    [[nodiscard]] bool operator==(const PhysicsLayerParams&) const = default;
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct PhysicsLayersTuningParams {
    static constexpr std::string_view TuningName = "physics_layers";

    PhysicsLayerMap<PhysicsLayerParams> Layers = MakeEnginePhysicsLayers();

    [[nodiscard]] static PhysicsLayerMap<PhysicsLayerParams> MakeEnginePhysicsLayers();
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

enum class BodyMotionKind : u8 {
    Static = 0,
    Kinematic = 1,
    Dynamic = 2,
};

[[nodiscard]] constexpr u8 MotionBit(BodyMotionKind Motion) noexcept {
    return static_cast<u8>(1u << static_cast<u8>(Motion));
}

inline constexpr u8 StaticBodyMotionMask = MotionBit(BodyMotionKind::Static);
inline constexpr u8 KinematicBodyMotionMask = MotionBit(BodyMotionKind::Kinematic);
inline constexpr u8 DynamicBodyMotionMask = MotionBit(BodyMotionKind::Dynamic);
inline constexpr u8 StaticAndKinematicMotionMask = StaticBodyMotionMask | KinematicBodyMotionMask;
inline constexpr u8 AllBodyMotionsMask = StaticBodyMotionMask | KinematicBodyMotionMask | DynamicBodyMotionMask;

enum class ColliderShapeKind : u8 {
    Box = 0,
    Sphere = 1,
    Capsule = 2,
    Cylinder = 3,
    ConvexHull = 4,
    StaticTriangleMesh = 5,
};

struct PhysicsQueryFilter {
    u32 LayerMask = AllPhysicsLayersMask;
    u8 MotionMask = AllBodyMotionsMask;
    bool IgnoreSensors = true;
    std::span<const world::EntityId> IgnoreEntities{};
};

// Static level triangles for a navigation mesh, three corners each, as offsets from Origin: a point near the geometry
// on a NavigationOriginGridM grid, so the float corners stay exact anywhere in a large world and a small level edit
// keeps the same origin.
struct NavigationGeometry {
    static constexpr f64 NavigationOriginGridM = 1024.0;

    core::WorldPosition64 Origin{};
    std::vector<core::Vec3> Triangles;
};

struct RaycastQuery {
    core::WorldPosition64 Origin{};
    core::Vec3 Direction{0.0f, -1.0f, 0.0f};
    f64 MaxDistance = 1000.0;
    PhysicsQueryFilter Filter{};
};

struct RaycastHit {
    bool Hit = false;
    core::WorldPosition64 Position{};
    core::Vec3 Normal{0.0f, 1.0f, 0.0f};
    f64 Distance = 0.0;
    f64 Fraction = 1.0;
    world::EntityId Entity{};
    SurfaceType Surface = SurfaceType::Default;
    core::StringId Layer = DefaultPhysicsLayer;
    bool IsSensor = false;
};

struct SphereSweepQuery {
    core::WorldPosition64 Start{};
    core::WorldPosition64 End{};
    f32 Radius = 0.25f;
    PhysicsQueryFilter Filter{};
};

struct CapsuleSweepQuery {
    core::WorldPosition64 Start{};
    core::WorldPosition64 End{};
    core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
    f32 HalfHeight = 0.55f;
    f32 Radius = 0.35f;
    PhysicsQueryFilter Filter{};
};

struct SweepHit {
    bool Hit = false;
    core::WorldPosition64 CentroidAtHit{};
    core::WorldPosition64 ContactPoint{};
    core::Vec3 Normal{0.0f, 1.0f, 0.0f};
    f64 Fraction = 1.0;
    world::EntityId Entity{};
    SurfaceType Surface = SurfaceType::Default;
    core::StringId Layer = DefaultPhysicsLayer;
    bool IsSensor = false;
};

struct SphereOverlapQuery {
    core::WorldPosition64 Center{};
    f32 Radius = 0.5f;
    PhysicsQueryFilter Filter{};
};

struct BoxOverlapQuery {
    core::WorldPosition64 Center{};
    core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 HalfExtents{0.5f, 0.5f, 0.5f};
    PhysicsQueryFilter Filter{};
};

struct CapsuleOverlapQuery {
    core::WorldPosition64 Center{};
    core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
    f32 HalfHeight = 0.55f;
    f32 Radius = 0.35f;
    PhysicsQueryFilter Filter{};
};

struct OverlapHit {
    world::EntityId Entity{};
    core::WorldPosition64 ContactPoint{};
    core::Vec3 PenetrationNormal{0.0f, 1.0f, 0.0f};
    f32 PenetrationDepthM = 0.0f;
    SurfaceType Surface = SurfaceType::Default;
    core::StringId Layer = DefaultPhysicsLayer;
    bool IsSensor = false;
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
