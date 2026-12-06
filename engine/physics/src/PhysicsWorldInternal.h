#pragma once

#include <array>
#include <cmath>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "JoltHeaders.h"
#include "JoltJobSystemAdapter.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Math.h"
#include "plana/core/Timer.h"
#include "plana/core/Types.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/world/World.h"

namespace plana::physics {

using core::IsFiniteVec3;
using core::SafeNormalizeQuat;

[[nodiscard]] inline bool IsFiniteWorldPosition(const core::WorldPosition64& Position) noexcept {
    return std::isfinite(Position.X) && std::isfinite(Position.Y) && std::isfinite(Position.Z);
}

[[nodiscard]] inline JPH::RVec3 ToJoltRVec3(const core::WorldPosition64& Position) noexcept {
    return {Position.X, Position.Y, Position.Z};
}

[[nodiscard]] inline core::WorldPosition64 FromJoltRVec3(JPH::RVec3Arg Vector) noexcept {
    return core::WorldPosition64{
        static_cast<f64>(Vector.GetX()),
        static_cast<f64>(Vector.GetY()),
        static_cast<f64>(Vector.GetZ()),
    };
}

[[nodiscard]] inline JPH::Vec3 ToJoltVec3(const core::Vec3& Vector) noexcept {
    if (!IsFiniteVec3(Vector)) {
        return JPH::Vec3::sZero();
    }
    return {Vector.x, Vector.y, Vector.z};
}

[[nodiscard]] inline core::Vec3 FromJoltVec3(JPH::Vec3Arg Vector) noexcept {
    return core::Vec3{Vector.GetX(), Vector.GetY(), Vector.GetZ()};
}

[[nodiscard]] inline JPH::Quat ToJoltQuat(const core::Quat& Rotation) noexcept {
    const core::Quat Normalized = SafeNormalizeQuat(Rotation);
    return JPH::Quat(Normalized.x, Normalized.y, Normalized.z, Normalized.w).Normalized();
}

[[nodiscard]] inline core::Quat FromJoltQuat(JPH::QuatArg Rotation) noexcept {
    const JPH::Quat Normalized = Rotation.Normalized();
    return SafeNormalizeQuat(core::Quat{Normalized.GetW(), Normalized.GetX(), Normalized.GetY(), Normalized.GetZ()});
}

[[nodiscard]] constexpr JPH::ObjectLayer ToObjectLayer(PhysicsLayer Layer) noexcept {
    return static_cast<JPH::ObjectLayer>(Layer);
}

[[nodiscard]] constexpr PhysicsLayer FromObjectLayer(JPH::ObjectLayer Layer) noexcept {
    if (Layer < static_cast<JPH::ObjectLayer>(PhysicsLayer::Count)) {
        return static_cast<PhysicsLayer>(Layer);
    }
    return PhysicsLayer::StaticWorld;
}

class SurfacePhysicsMaterial final : public JPH::PhysicsMaterial {
public:
    explicit SurfacePhysicsMaterial(SurfaceType InSurface) noexcept
        : Surface(InSurface) {}

    [[nodiscard]] const char* GetDebugName() const override {
        // Jolt keeps the pointer; core::EnumName always views a static, null-terminated string.
        return core::EnumName(Surface).data();
    }

    SurfaceType Surface = SurfaceType::Default;
};

struct BroadPhaseLayers {
    static constexpr JPH::BroadPhaseLayer NonMoving{0};
    static constexpr JPH::BroadPhaseLayer Moving{1};
    static constexpr JPH::uint Count = 2;
};

class BroadPhaseLayerMap final : public JPH::BroadPhaseLayerInterface {
public:
    BroadPhaseLayerMap() {
        LayerMap[static_cast<usize>(PhysicsLayer::StaticWorld)] = BroadPhaseLayers::NonMoving;
        LayerMap[static_cast<usize>(PhysicsLayer::DynamicProp)] = BroadPhaseLayers::Moving;
        LayerMap[static_cast<usize>(PhysicsLayer::Character)] = BroadPhaseLayers::Moving;
        LayerMap[static_cast<usize>(PhysicsLayer::VehicleChassis)] = BroadPhaseLayers::Moving;
        LayerMap[static_cast<usize>(PhysicsLayer::TriggerSensor)] = BroadPhaseLayers::Moving;
        LayerMap[static_cast<usize>(PhysicsLayer::Debris)] = BroadPhaseLayers::Moving;
        LayerMap[static_cast<usize>(PhysicsLayer::Ragdoll)] = BroadPhaseLayers::Moving;
        LayerMap[static_cast<usize>(PhysicsLayer::Hitbox)] = BroadPhaseLayers::Moving;
    }

    [[nodiscard]] JPH::uint GetNumBroadPhaseLayers() const override {
        return BroadPhaseLayers::Count;
    }

    [[nodiscard]] JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer Layer) const override {
        const auto Index = static_cast<usize>(Layer);
        if (Index < LayerMap.size()) {
            return LayerMap[Index];
        }
        return BroadPhaseLayers::NonMoving;
    }

#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
    [[nodiscard]] const char* GetBroadPhaseLayerName(JPH::BroadPhaseLayer Layer) const override {
        if (Layer == BroadPhaseLayers::NonMoving) {
            return "NonMoving";
        }
        return "Moving";
    }
#endif

private:
    std::array<JPH::BroadPhaseLayer, static_cast<usize>(PhysicsLayer::Count)> LayerMap{};
};

class ObjectVsBroadPhaseFilter final : public JPH::ObjectVsBroadPhaseLayerFilter {
public:
    [[nodiscard]] bool ShouldCollide(JPH::ObjectLayer Layer1, JPH::BroadPhaseLayer Layer2) const override {
        const PhysicsLayer EngineLayer = FromObjectLayer(Layer1);
        if (EngineLayer == PhysicsLayer::StaticWorld) {
            return Layer2 == BroadPhaseLayers::Moving;
        }
        return true;
    }
};

class ObjectLayerPairCollisionFilter final : public JPH::ObjectLayerPairFilter {
public:
    [[nodiscard]] bool ShouldCollide(JPH::ObjectLayer Object1, JPH::ObjectLayer Object2) const override {
        const PhysicsLayer LayerA = FromObjectLayer(Object1);
        const PhysicsLayer LayerB = FromObjectLayer(Object2);
        // Hitbox volumes are query-only (raycast/sweep) and never participate in rigid-body solver.
        if (LayerA == PhysicsLayer::Hitbox || LayerB == PhysicsLayer::Hitbox) {
            return false;
        }
        if (LayerA == PhysicsLayer::StaticWorld && LayerB == PhysicsLayer::StaticWorld) {
            return false;
        }
        if (LayerA == PhysicsLayer::TriggerSensor && LayerB == PhysicsLayer::TriggerSensor) {
            return false;
        }
        if ((LayerA == PhysicsLayer::TriggerSensor && LayerB == PhysicsLayer::StaticWorld) ||
            (LayerB == PhysicsLayer::TriggerSensor && LayerA == PhysicsLayer::StaticWorld)) {
            return false;
        }
        // CharacterVirtual sweeps & pushes world geometry via ExtendedUpdate +
        // CharacterVsCharacter; its inner body pairs in the rigid-body solver strictly with
        // TriggerSensor volumes.
        if (LayerA == PhysicsLayer::Character || LayerB == PhysicsLayer::Character) {
            const PhysicsLayer Other = (LayerA == PhysicsLayer::Character) ? LayerB : LayerA;
            return Other == PhysicsLayer::TriggerSensor;
        }
        return true;
    }
};

class MaskedObjectLayerFilter final : public JPH::ObjectLayerFilter {
public:
    explicit MaskedObjectLayerFilter(u32 InLayerMask) noexcept
        : LayerMask(InLayerMask) {}

    [[nodiscard]] bool ShouldCollide(JPH::ObjectLayer Layer) const override {
        const PhysicsLayer EngineLayer = FromObjectLayer(Layer);
        return (LayerMask & LayerBit(EngineLayer)) != 0;
    }

private:
    u32 LayerMask = AllPhysicsLayersMask;
};

class QueryBodyExclusionFilter final : public JPH::BodyFilter {
public:
    QueryBodyExclusionFilter(
        JPH::BodyID InIgnore1,
        JPH::BodyID InIgnore2,
        bool InIgnoreSensors,
        const JPH::BodyLockInterface* InLockInterface,
        u64 InIgnoreEntityKey1 = 0ULL,
        u64 InIgnoreEntityKey2 = 0ULL
    ) noexcept
        : Ignore1(InIgnore1)
        , Ignore2(InIgnore2)
        , IgnoreEntityKey1(InIgnoreEntityKey1)
        , IgnoreEntityKey2(InIgnoreEntityKey2)
        , IgnoreSensors(InIgnoreSensors)
        , LockInterface(InLockInterface) {}

    [[nodiscard]] bool ShouldCollide(const JPH::BodyID& BodyId) const override {
        return BodyId != Ignore1 && BodyId != Ignore2;
    }

    [[nodiscard]] bool ShouldCollideLocked(const JPH::Body& Body) const override {
        if (Body.GetID() == Ignore1 || Body.GetID() == Ignore2) {
            return false;
        }
        const u64 BodyUserKey = Body.GetUserData();
        if ((IgnoreEntityKey1 != 0ULL && BodyUserKey == IgnoreEntityKey1) ||
            (IgnoreEntityKey2 != 0ULL && BodyUserKey == IgnoreEntityKey2)) {
            return false;
        }
        if (IgnoreSensors && Body.IsSensor()) {
            return false;
        }
        return true;
    }

private:
    JPH::BodyID Ignore1{};
    JPH::BodyID Ignore2{};
    u64 IgnoreEntityKey1 = 0ULL;
    u64 IgnoreEntityKey2 = 0ULL;
    bool IgnoreSensors = true;
    [[maybe_unused]] const JPH::BodyLockInterface* LockInterface = nullptr;
};

enum class BodyOwnerKind : u8 {
    StandaloneCollider = 0,
    VehicleChassis = 1,
    CharacterInner = 2,
};

struct TrackedBodyRecord {
    world::EntityId Entity{};
    JPH::BodyID BodyId{};
    BodyMotionKind MotionKind = BodyMotionKind::Static;
    PhysicsLayer Layer = PhysicsLayer::StaticWorld;
    SurfaceType Surface = SurfaceType::Default;
    f32 FrictionOverride = -1.0f;
    f32 RestitutionOverride = -1.0f;
    bool IsSensor = false;
    BodyOwnerKind Owner = BodyOwnerKind::StandaloneCollider;
    u64 ShapeHash = 0;
    u64 SettingsHash = 0;
    core::WorldPosition64 LastPosition{};
    core::Quat LastRotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 LastScale{1.0f, 1.0f, 1.0f};
    core::Vec3 LastLinearVelocity{0.0f, 0.0f, 0.0f};
    core::Vec3 LastAngularVelocity{0.0f, 0.0f, 0.0f};
};

class WorldContactListener final : public JPH::ContactListener {
public:
    void ClearPending();
    [[nodiscard]] std::vector<CollisionContactEvent> DrainSortedEvents();

    void OnContactAdded(
        const JPH::Body& Body1,
        const JPH::Body& Body2,
        const JPH::ContactManifold& Manifold,
        JPH::ContactSettings& Settings
    ) override;

private:
    std::mutex Mutex;
    std::vector<CollisionContactEvent> Pending;
};

class WheelGroundObjectLayerFilter final : public JPH::ObjectLayerFilter {
public:
    [[nodiscard]] bool ShouldCollide(JPH::ObjectLayer Layer) const override {
        const PhysicsLayer EngineLayer = FromObjectLayer(Layer);
        return EngineLayer == PhysicsLayer::StaticWorld || EngineLayer == PhysicsLayer::DynamicProp ||
            EngineLayer == PhysicsLayer::VehicleChassis;
    }
};

struct TrackedVehicleRecord {
    world::EntityId Entity{};
    JPH::BodyID ChassisBodyId{};
    std::string ProfileName;
    VehicleTuningParams ActiveTuning{};
    u64 AppliedTuningRevision = 0;

    WheelGroundObjectLayerFilter WheelLayerFilter{};
    JPH::Ref<JPH::VehicleCollisionTesterCastCylinder> CollisionTester;
    JPH::Ref<JPH::VehicleConstraint> Constraint;
    JPH::WheeledVehicleController* Controller = nullptr;

    core::WorldPosition64 LastPosition{};
    core::Quat LastRotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 LastScale{1.0f, 1.0f, 1.0f};
    bool HandbrakeActive = false;
    std::array<SurfaceType, 4> WheelSurfaces{
        SurfaceType::Asphalt,
        SurfaceType::Asphalt,
        SurfaceType::Asphalt,
        SurfaceType::Asphalt,
    };
};

class CharacterPushContactListener final : public JPH::CharacterContactListener {
public:
    void OnContactAdded(
        const JPH::CharacterVirtual* /*InCharacter*/,
        const JPH::CharacterContact& /*InContact*/,
        JPH::CharacterContactSettings& IoSettings
    ) override {
        IoSettings.mCanPushCharacter = true;
        IoSettings.mCanReceiveImpulses = true;
    }

    void OnContactPersisted(
        const JPH::CharacterVirtual* /*InCharacter*/,
        const JPH::CharacterContact& /*InContact*/,
        JPH::CharacterContactSettings& IoSettings
    ) override {
        IoSettings.mCanPushCharacter = true;
        IoSettings.mCanReceiveImpulses = true;
    }
};

struct TrackedCharacterRecord {
    world::EntityId Entity{};
    std::string ProfileName;
    CharacterTuningParams ActiveTuning{};
    u64 AppliedTuningRevision = 0;

    JPH::Ref<JPH::CharacterVirtual> Character;
    JPH::RefConst<JPH::Shape> StandingShape;
    JPH::RefConst<JPH::Shape> CrouchingShape;

    core::WorldPosition64 LastPosition{};
    core::Quat LastRotation{1.0f, 0.0f, 0.0f, 0.0f};

    // Which capsule the CharacterVirtual currently holds (mirror of CharacterControllerComponent::UsingCrouchShape,
    // which is the carried state; coyote / jump buffer timers live only on the component).
    bool AppliedCrouchShape = false;
    bool RegisteredInVsCharacter = false;
    CharacterMovementState CachedState = CharacterMovementState::Grounded;
    bool CachedGrounded = false;
};

struct TrackedRagdollRecord {
    world::EntityId Entity{};
    u32 GroupId = 1u;
    std::string ProfileName;
    RagdollTuningParams ActiveTuning{};
    u64 AppliedTuningRevision = 0;
    f32 ReferenceHipsHeightM = 0.92f;
    core::Quat HipsTPoseModelRotation{1.0f, 0.0f, 0.0f, 0.0f};
    std::array<core::Quat, RagdollLimbCount> LimbTPoseModelRotations{};
    JPH::Ref<JPH::RagdollSettings> Settings;
    JPH::Ref<JPH::Ragdoll> RagdollInstance;
    std::array<RagdollLimbPose, RagdollLimbCount> LimbPoses{};
};

// Active Jolt Physics simulation state whose lifetime is strictly bounded between
// AcquireJoltGlobalTypes() in Initialize() and ReleaseJoltGlobalTypes() in Shutdown().
struct JoltSimulationState {
    core::JobSystem* Jobs = nullptr;
    asset::AssetManager* Assets = nullptr;
    u64 AppliedSurfaceRevision = 0;
    u32 NextCharacterId = 1u;
    u32 NextRagdollGroupId = 1u;
    // Collider mesh paths whose fallback (box, hull, skipped triangles) was already logged; a collider whose
    // mesh failed is rebuilt every tick, so its warning is logged once.
    std::set<std::string, std::less<>> WarnedColliderMeshes;

    std::array<JPH::RefConst<SurfacePhysicsMaterial>, static_cast<usize>(SurfaceType::Count)> JoltMaterials{};
    JPH::RefConst<JPH::Shape> EmptyCharacterShape;

    BroadPhaseLayerMap BroadPhaseLayers;
    ObjectVsBroadPhaseFilter ObjectVsBroadPhaseLayerFilterInstance;
    ObjectLayerPairCollisionFilter ObjectPairFilter;
    WorldContactListener ContactCollector;
    CharacterPushContactListener CharacterContactCollector;
    JPH::CharacterVsCharacterCollisionSimple CharacterVsCharacter;

    std::unique_ptr<JPH::TempAllocatorImpl> TempAllocator;
    JoltJobSystemAdapter JobAdapter;
    JPH::PhysicsSystem JoltSystem;

    std::unordered_map<u64, TrackedBodyRecord> BodiesByEntity;
    std::unordered_map<u64, std::unique_ptr<TrackedVehicleRecord>> VehiclesByEntity;
    std::unordered_map<u64, std::unique_ptr<TrackedCharacterRecord>> CharactersByEntity;
    std::unordered_map<u64, std::unique_ptr<TrackedRagdollRecord>> RagdollsByEntity;
    std::vector<CollisionContactEvent> LastContacts;

    f64 LastStepDurationMs = 0.0;
    f64 LastFixedDeltaSec = 1.0 / 60.0;
    u64 StepsExecuted = 0;

    [[nodiscard]] SurfaceType ResolveSubShapeSurface(const JPH::Body& Body, const JPH::SubShapeID& SubShapeId) const;
    [[nodiscard]] JPH::BodyID FindBodyId(world::EntityId Entity) const noexcept;
    void DestroyTrackedEntity(world::EntityId Entity);
};

struct PhysicsWorld::ImplState {
    PhysicsWorldConfig Config{};
    SurfaceMaterialTable Surfaces;
    VehicleTuningStore VehicleTuning;
    CharacterTuningStore CharacterTuning;
    RagdollTuningStore RagdollTuning;
    world::WorldLifecycleSubscription WorldDestroyedSub;
    std::unique_ptr<JoltSimulationState> Sim;
};

[[nodiscard]] SurfaceType ExtractMaterialSurface(const JPH::PhysicsMaterial* Material) noexcept;

void DestroyTrackedVehicle(JoltSimulationState& Sim, world::EntityId Entity);
void DestroyAllTrackedVehicles(JoltSimulationState& Sim);
void SyncVehiclesFromWorld(
    PhysicsWorld::ImplState& State,
    JoltSimulationState& Sim,
    world::World& TargetWorld,
    f64 FixedDeltaSec
);
void StepVehiclesPreUpdate(
    PhysicsWorld::ImplState& State,
    JoltSimulationState& Sim,
    world::World& TargetWorld,
    f64 FixedDeltaSec
);
void SyncVehiclesToWorld(PhysicsWorld::ImplState& State, JoltSimulationState& Sim, world::World& TargetWorld);
void EmitVehicleDebugDraw(
    const JoltSimulationState& Sim,
    const world::World& TargetWorld,
    world::DebugDrawBuffer& OutDebugDraw,
    const core::WorldPosition64& ViewOrigin,
    const PhysicsDebugDrawSettings& Settings
);
[[nodiscard]] nlohmann::json InspectVehicles(const JoltSimulationState& Sim);

void DestroyTrackedCharacter(JoltSimulationState& Sim, world::EntityId Entity);
void DestroyAllTrackedCharacters(JoltSimulationState& Sim);
void SyncCharactersFromWorld(
    PhysicsWorld::ImplState& State,
    JoltSimulationState& Sim,
    world::World& TargetWorld,
    f64 FixedDeltaSec
);
void StepCharacters(
    PhysicsWorld& Physics,
    PhysicsWorld::ImplState& State,
    JoltSimulationState& Sim,
    world::World& TargetWorld,
    f64 FixedDeltaSec
);
void SyncCharactersToWorld(PhysicsWorld::ImplState& State, JoltSimulationState& Sim, world::World& TargetWorld);
void EmitCharacterDebugDraw(
    const JoltSimulationState& Sim,
    const world::World& TargetWorld,
    world::DebugDrawBuffer& OutDebugDraw,
    const core::WorldPosition64& ViewOrigin,
    const PhysicsDebugDrawSettings& Settings
);
[[nodiscard]] nlohmann::json InspectCharacters(
    const JoltSimulationState& Sim,
    const world::World* OptionalWorld = nullptr
);

void SetTrackedCharacterPresence(JoltSimulationState& Sim, world::EntityId Entity, bool ActiveInWorld);
void TeleportTrackedCharacter(
    JoltSimulationState& Sim,
    world::EntityId Entity,
    const core::WorldPosition64& Position,
    const core::Quat& Rotation
);

void DestroyTrackedRagdoll(JoltSimulationState& Sim, world::EntityId Entity);
void DestroyAllTrackedRagdolls(JoltSimulationState& Sim);
void SyncRagdollsFromWorld(
    PhysicsWorld& Physics,
    PhysicsWorld::ImplState& State,
    JoltSimulationState& Sim,
    world::World& TargetWorld,
    f64 FixedDeltaSec
);
void SyncRagdollsToWorld(
    PhysicsWorld& Physics,
    PhysicsWorld::ImplState& State,
    JoltSimulationState& Sim,
    world::World& TargetWorld,
    f64 FixedDeltaSec
);
void EmitRagdollDebugDraw(
    const JoltSimulationState& Sim,
    const world::World& TargetWorld,
    world::DebugDrawBuffer& OutDebugDraw,
    const core::WorldPosition64& ViewOrigin,
    const PhysicsDebugDrawSettings& Settings
);
[[nodiscard]] nlohmann::json InspectRagdolls(
    const JoltSimulationState& Sim,
    const world::World* OptionalWorld = nullptr
);

}  // namespace plana::physics
