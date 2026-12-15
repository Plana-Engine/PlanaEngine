#pragma once

#include <array>
#include <cmath>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "JoltHeaders.h"
#include "JoltJobSystemAdapter.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/EngineRates.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Math.h"
#include "plana/core/Timer.h"
#include "plana/core/Types.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/world/SystemWorld.h"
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
    CharacterInner = 1,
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
    // A kinematic body was moved toward a new Transform last tick and still has the velocity that got it there.
    bool KinematicMoving = false;
    // Where the body was created.
    core::WorldPosition64 StartPosition{};
    core::Quat StartRotation{1.0f, 0.0f, 0.0f, 0.0f};
};

// Whether the body is level geometry a navigation mesh is built from (PhysicsWorld::CollectNavigationTriangles).
[[nodiscard]] bool IsNavigationGeometry(const TrackedBodyRecord& Record) noexcept;

class WorldContactListener final : public JPH::ContactListener {
public:
    void ClearPending();
    [[nodiscard]] std::vector<CollisionMessage> DrainSortedEvents();

    void OnContactAdded(
        const JPH::Body& Body1,
        const JPH::Body& Body2,
        const JPH::ContactManifold& Manifold,
        JPH::ContactSettings& Settings
    ) override;

private:
    std::mutex Mutex;
    std::vector<CollisionMessage> Pending;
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
    // The component the CharacterVirtual was last set up from; a changed one is applied again.
    CharacterControllerComponent ActiveTuning{};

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
    // The Ragdoll component values the simulated bodies were last given.
    RagdollComponent ActiveTuning{};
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
    // Ragdolls ActivateRagdoll started since the last physics.sync_from_world, with the velocity the character had:
    // that sync marks their RagdollRuntime active and puts their CharacterControllerRuntime into the Ragdoll state.
    std::map<world::EntityId, core::Vec3> StartedRagdolls;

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

    // The Jolt objects made for entities (bodies, characters, ragdolls): backend handles that cannot live in a
    // component, so they stay here, keyed by the entity they were made for. The world is the source: each sync builds
    // them from the entity's components and destroys the ones whose entity or component is gone (no despawn hook), so
    // dropping these tables only rebuilds the objects. Jolt's body user data is the EntityId (Pack64) the other way.
    std::map<world::EntityId, TrackedBodyRecord> BodiesByEntity;
    std::map<world::EntityId, std::unique_ptr<TrackedCharacterRecord>> CharactersByEntity;
    std::map<world::EntityId, std::unique_ptr<TrackedRagdollRecord>> RagdollsByEntity;
    std::vector<CollisionMessage> LastContacts;

    f64 LastStepDurationMs = 0.0;
    f64 LastFixedDeltaSec = core::DefaultFixedTickSec;
    u64 StepsExecuted = 0;
    // WarnNearCapacity has logged the body count / these Jolt update errors.
    bool WarnedBodyCapacity = false;
    u32 WarnedUpdateErrors = 0;

    [[nodiscard]] SurfaceType ResolveSubShapeSurface(const JPH::Body& Body, const JPH::SubShapeID& SubShapeId) const;
    [[nodiscard]] JPH::BodyID FindBodyId(world::EntityId Entity) const noexcept;
};

struct PhysicsWorld::ImplState {
    PhysicsWorldConfig Config{};
    // The surface_materials tuning resource as the last sync_from_world read it, for this tick's step.
    SurfaceMaterialsTuningParams Surfaces{};
    u64 SurfacesRevision = 0;
    // Counts changes to the navigation geometry (GetNavigationGeometryVersion); kept outside Sim so a rebuilt
    // simulation never repeats an earlier value.
    u64 NavigationGeometryVersion = 0;
    std::unique_ptr<JoltSimulationState> Sim;

    // Notes a change to this body (added, removed or reshaped), if it is navigation geometry.
    void NoteBodyChange(const TrackedBodyRecord& Record) noexcept {
        if (IsNavigationGeometry(Record)) {
            ++NavigationGeometryVersion;
        }
    }
};

[[nodiscard]] SurfaceType ExtractMaterialSurface(const JPH::PhysicsMaterial* Material) noexcept;

void DestroyTrackedCharacter(JoltSimulationState& Sim, world::EntityId Entity);
void DestroyAllTrackedCharacters(JoltSimulationState& Sim);
// What SyncCharactersFromWorld reads: a capsule follows its enabled character.
using CharacterSourceWorld = world::SystemWorld<
    world::Reads<
        world::TransformComponent,
        CharacterControllerComponent,
        CharacterControllerRuntimeComponent,
        CharacterExternalControlComponent>,
    world::Writes<>>;
void SyncCharactersFromWorld(JoltSimulationState& Sim, CharacterSourceWorld TargetWorld);
// What StepCharacters touches: move input and requests in, the character's runtime state out.
using CharacterStepWorld = world::SystemWorld<
    world::Reads<
        world::TransformComponent,
        CharacterControllerComponent,
        CharacterMoveInputComponent,
        CharacterExternalControlComponent>,
    world::Writes<CharacterControllerRuntimeComponent, RagdollRuntimeComponent>,
    world::Sends<>,
    world::Takes<CharacterJumpRequest, CharacterRootMotionRequest, CharacterAnimationTurnRequest>>;
void StepCharacters(
    PhysicsWorld& Physics,
    PhysicsWorld::ImplState& State,
    JoltSimulationState& Sim,
    CharacterStepWorld TargetWorld,
    f64 FixedDeltaSec
);
// What SyncCharactersToWorld touches: a character's Transform follows its capsule unless something else drives it.
using CharacterResultWorld = world::SystemWorld<
    world::Reads<CharacterControllerComponent, CharacterExternalControlComponent, CharacterControllerRuntimeComponent>,
    world::Writes<world::TransformComponent>>;
void SyncCharactersToWorld(JoltSimulationState& Sim, CharacterResultWorld TargetWorld);
void EmitCharacterDebugDraw(
    const JoltSimulationState& Sim,
    PhysicsDebugDrawWorld TargetWorld,
    world::DebugDrawBuffer& OutDebugDraw,
    const core::WorldPosition64& ViewOrigin,
    const PhysicsDebugDrawSettings& Settings
);
[[nodiscard]] core::Json InspectCharacters(const JoltSimulationState& Sim, const world::World* OptionalWorld = nullptr);

void SetTrackedCharacterPresence(JoltSimulationState& Sim, world::EntityId Entity, bool ActiveInWorld);
void TeleportTrackedCharacter(
    JoltSimulationState& Sim,
    world::EntityId Entity,
    const core::WorldPosition64& Position,
    const core::Quat& Rotation
);

void DestroyTrackedRagdoll(JoltSimulationState& Sim, world::EntityId Entity);
void DestroyAllTrackedRagdolls(JoltSimulationState& Sim);
// What SyncRagdollsFromWorld touches: ragdolls switched off or asked to get up hand the body back to the character.
using RagdollSourceWorld = world::SystemWorld<
    world::Reads<CharacterControllerComponent, RagdollComponent>,
    world::Writes<world::TransformComponent, CharacterControllerRuntimeComponent, RagdollRuntimeComponent>,
    world::Sends<>,
    world::Takes<RagdollRecoverRequest>>;
void SyncRagdollsFromWorld(
    PhysicsWorld& Physics,
    JoltSimulationState& Sim,
    RagdollSourceWorld TargetWorld,
    f64 FixedDeltaSec
);
void SyncRagdollsToWorld(
    PhysicsWorld& Physics,
    JoltSimulationState& Sim,
    RagdollRecoveryWorld TargetWorld,
    f64 FixedDeltaSec
);
void EmitRagdollDebugDraw(
    const JoltSimulationState& Sim,
    PhysicsDebugDrawWorld TargetWorld,
    world::DebugDrawBuffer& OutDebugDraw,
    const core::WorldPosition64& ViewOrigin,
    const PhysicsDebugDrawSettings& Settings
);
[[nodiscard]] core::Json InspectRagdolls(const JoltSimulationState& Sim, const world::World* OptionalWorld = nullptr);

}  // namespace plana::physics
