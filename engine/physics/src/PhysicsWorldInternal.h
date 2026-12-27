#pragma once

#include <array>
#include <cmath>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <unordered_set>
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

struct BroadPhaseLayers {
    static constexpr JPH::BroadPhaseLayer NonMoving{0};
    static constexpr JPH::BroadPhaseLayer Moving{1};
    static constexpr JPH::uint Count = 2;
};

inline constexpr JPH::ObjectLayer ObjectLayerIndexMask = 0x1Fu;
inline constexpr JPH::ObjectLayer ObjectLayerMovingBit = 0x20u;

[[nodiscard]] constexpr JPH::ObjectLayer EncodeObjectLayer(u8 LayerIndex, JPH::BroadPhaseLayer BroadPhase) noexcept {
    return static_cast<JPH::ObjectLayer>(
        (static_cast<JPH::ObjectLayer>(LayerIndex) & ObjectLayerIndexMask) |
        (BroadPhase == BroadPhaseLayers::Moving ? ObjectLayerMovingBit : 0u)
    );
}

[[nodiscard]] constexpr u8 DecodeLayerIndex(JPH::ObjectLayer Layer) noexcept {
    return static_cast<u8>(Layer & ObjectLayerIndexMask);
}

[[nodiscard]] constexpr bool DecodeLayerIsMoving(JPH::ObjectLayer Layer) noexcept {
    return (Layer & ObjectLayerMovingBit) != 0u;
}

[[nodiscard]] constexpr BodyMotionKind FromJoltMotionType(JPH::EMotionType Kind) noexcept {
    switch (Kind) {
        case JPH::EMotionType::Static:
            return BodyMotionKind::Static;
        case JPH::EMotionType::Kinematic:
            return BodyMotionKind::Kinematic;
        case JPH::EMotionType::Dynamic:
            return BodyMotionKind::Dynamic;
    }
    return BodyMotionKind::Static;
}

struct CompiledPhysicsLayers {
    static constexpr u8 DefaultIndex = 0;
    static constexpr u8 CharacterIndex = 1;
    static constexpr u8 DebrisIndex = 2;
    static constexpr u8 RagdollIndex = 3;
    static constexpr u8 HitboxIndex = 4;

    usize Count = 0;
    std::array<core::StringId, MaxPhysicsLayers> Names{};
    PhysicsLayerMap<u8> IndexByName{};
    std::array<u32, MaxPhysicsLayers> CollisionMasks{};
    u32 DefaultSensorDetectMask = 0;
    // The default layer is wall and floor whatever the project's table says.
    u32 WallMask = 1u << DefaultIndex;

    [[nodiscard]] static CompiledPhysicsLayers Compile(const PhysicsLayersTuningParams& Tuning);

    [[nodiscard]] std::optional<u8> FindIndex(core::StringId Name) const noexcept {
        const auto Found = IndexByName.find(Name);
        if (Found == IndexByName.end()) {
            return std::nullopt;
        }
        return Found->second;
    }

    // A character stands on the default layer whatever the project's table says.
    [[nodiscard]] u32 CharacterCollisionMask() const noexcept {
        return (1u << DefaultIndex) | CollisionMasks[CharacterIndex];
    }

    [[nodiscard]] core::StringId NameOf(u8 Index) const noexcept {
        if (Index < Count) {
            return Names[Index];
        }
        return DefaultPhysicsLayer;
    }

    [[nodiscard]] core::StringId NameFromObjectLayer(JPH::ObjectLayer ObjectLayer) const noexcept {
        return NameOf(DecodeLayerIndex(ObjectLayer));
    }
};

class SurfacePhysicsMaterial final : public JPH::PhysicsMaterial {
public:
    explicit SurfacePhysicsMaterial(SurfaceType InSurface) noexcept
        : Surface(InSurface) {}

    [[nodiscard]] const char* GetDebugName() const override {
        return core::EnumName(Surface).data();
    }

    SurfaceType Surface = SurfaceType::Default;
};

class BroadPhaseLayerMap final : public JPH::BroadPhaseLayerInterface {
public:
    [[nodiscard]] JPH::uint GetNumBroadPhaseLayers() const override {
        return BroadPhaseLayers::Count;
    }

    [[nodiscard]] JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer Layer) const override {
        return DecodeLayerIsMoving(Layer) ? BroadPhaseLayers::Moving : BroadPhaseLayers::NonMoving;
    }

#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
    [[nodiscard]] const char* GetBroadPhaseLayerName(JPH::BroadPhaseLayer Layer) const override {
        if (Layer == BroadPhaseLayers::NonMoving) {
            return "NonMoving";
        }
        return "Moving";
    }
#endif
};

class ObjectVsBroadPhaseFilter final : public JPH::ObjectVsBroadPhaseLayerFilter {
public:
    explicit ObjectVsBroadPhaseFilter(const CompiledPhysicsLayers* InLayers) noexcept
        : Layers(InLayers) {}

    [[nodiscard]] bool ShouldCollide(JPH::ObjectLayer Layer1, JPH::BroadPhaseLayer Layer2) const override {
        const u8 Index = DecodeLayerIndex(Layer1);
        if (Layers != nullptr && Index < Layers->Count && Layers->CollisionMasks[Index] == 0u) {
            return false;
        }
        if (!DecodeLayerIsMoving(Layer1)) {
            return Layer2 == BroadPhaseLayers::Moving;
        }
        return true;
    }

private:
    const CompiledPhysicsLayers* Layers = nullptr;
};

class ObjectLayerPairCollisionFilter final : public JPH::ObjectLayerPairFilter {
public:
    explicit ObjectLayerPairCollisionFilter(const CompiledPhysicsLayers* InLayers) noexcept
        : Layers(InLayers) {}

    [[nodiscard]] bool ShouldCollide(JPH::ObjectLayer Object1, JPH::ObjectLayer Object2) const override {
        if (!DecodeLayerIsMoving(Object1) && !DecodeLayerIsMoving(Object2)) {
            return false;
        }
        if (Layers == nullptr) {
            return false;
        }
        const u8 Index1 = DecodeLayerIndex(Object1);
        const u8 Index2 = DecodeLayerIndex(Object2);
        if (Index1 >= Layers->Count || Index2 >= Layers->Count) {
            return false;
        }
        return (Layers->CollisionMasks[Index1] & (1u << Index2)) != 0u;
    }

private:
    const CompiledPhysicsLayers* Layers = nullptr;
};

class MaskedObjectLayerFilter final : public JPH::ObjectLayerFilter {
public:
    explicit MaskedObjectLayerFilter(u32 InLayerMask) noexcept
        : LayerMask(InLayerMask) {}

    [[nodiscard]] bool ShouldCollide(JPH::ObjectLayer Layer) const override {
        const u8 Index = DecodeLayerIndex(Layer);
        return (LayerMask & (1u << Index)) != 0u;
    }

private:
    u32 LayerMask = AllPhysicsLayersMask;
};

class MovingOnlyBroadPhaseFilter final : public JPH::BroadPhaseLayerFilter {
public:
    [[nodiscard]] bool ShouldCollide(JPH::BroadPhaseLayer Layer) const override {
        return Layer == BroadPhaseLayers::Moving;
    }
};

// The World the bodies were last synced from; empty while there are none.
using SyncedWorld = std::optional<world::SystemWorld<world::Reads<>, world::Writes<>>>;

// A despawned entity keeps its body until the next physics.sync_from_world, but nothing finds it anymore.
[[nodiscard]] inline bool IsBodyEntityAlive(const SyncedWorld& Synced, world::EntityId Entity) noexcept {
    return !Synced || Synced->IsAlive(Entity);
}

class QueryBodyExclusionFilter final : public JPH::BodyFilter {
public:
    explicit QueryBodyExclusionFilter(
        const SyncedWorld& InSynced,
        const PhysicsQueryFilter& InFilter,
        JPH::BodyID InIgnoreBody = JPH::BodyID{}
    ) noexcept
        : Synced(InSynced)
        , IgnoreBody(InIgnoreBody)
        , IgnoreEntities(InFilter.IgnoreEntities)
        , MotionMask(InFilter.MotionMask)
        , IgnoreSensors(InFilter.IgnoreSensors) {}

    [[nodiscard]] bool ShouldCollide(const JPH::BodyID& BodyId) const override {
        return IgnoreBody.IsInvalid() || BodyId != IgnoreBody;
    }

    [[nodiscard]] bool ShouldCollideLocked(const JPH::Body& Body) const override {
        if (!IgnoreBody.IsInvalid() && Body.GetID() == IgnoreBody) {
            return false;
        }
        if (IgnoreSensors && Body.IsSensor()) {
            return false;
        }
        if ((MotionMask & MotionBit(FromJoltMotionType(Body.GetMotionType()))) == 0u) {
            return false;
        }
        const world::EntityId BodyEntity = world::EntityId::Unpack64(Body.GetUserData());
        return IsBodyEntityAlive(Synced, BodyEntity) && !std::ranges::contains(IgnoreEntities, BodyEntity);
    }

private:
    const SyncedWorld& Synced;
    JPH::BodyID IgnoreBody{};
    std::span<const world::EntityId> IgnoreEntities{};
    u8 MotionMask = AllBodyMotionsMask;
    bool IgnoreSensors = true;
};

enum class BodyOwnerKind : u8 {
    StandaloneCollider = 0,
    CharacterInner = 1,
};

struct AppliedBodySettings {
    RigidBodyComponent Body{};
    LockedAxesComponent Locked{};
    f32 Friction = 0.0f;
    f32 Restitution = 0.0f;

    bool operator==(const AppliedBodySettings&) const = default;
};

struct TrackedBodyRecord {
    world::EntityId Entity{};
    JPH::BodyID BodyId{};
    core::StringId Layer = DefaultPhysicsLayer;
    u8 LayerIndex = CompiledPhysicsLayers::DefaultIndex;
    bool IsSensor = false;
    BodyOwnerKind Owner = BodyOwnerKind::StandaloneCollider;
    std::vector<asset::MeshLease> ShapeMeshes;
    asset::TerrainLease ShapeTerrain{};
    ColliderComponent LastCollider{};
    AppliedBodySettings LastSettings{};
    core::WorldPosition64 LastPosition{};
    core::Quat LastRotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 LastScale{1.0f, 1.0f, 1.0f};
    u32 LastTeleportSerial = 0;
    bool KinematicMoving = false;
    u64 StepsWhenAdded = 0;

    [[nodiscard]] BodyMotionKind MotionKind() const noexcept {
        return LastSettings.Body.MotionKind;
    }
};

[[nodiscard]] bool IsNavigationGeometry(const TrackedBodyRecord& Record) noexcept;

// 1 or -1 per axis: which way a scale turns the shape round.
[[nodiscard]] core::Vec3 MirrorOf(const core::Vec3& Scale) noexcept;
[[nodiscard]] core::Quat MirroredRotation(const core::Quat& Rotation, const core::Vec3& Mirror) noexcept;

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
        const JPH::CharacterVirtual*,
        const JPH::CharacterContact&,
        JPH::CharacterContactSettings& IoSettings
    ) override {
        IoSettings.mCanPushCharacter = true;
        IoSettings.mCanReceiveImpulses = true;
    }

    void OnContactPersisted(
        const JPH::CharacterVirtual*,
        const JPH::CharacterContact&,
        JPH::CharacterContactSettings& IoSettings
    ) override {
        IoSettings.mCanPushCharacter = true;
        IoSettings.mCanReceiveImpulses = true;
    }
};

struct TrackedCharacterRecord {
    world::EntityId Entity{};
    CharacterControllerComponent AppliedController{};

    JPH::Ref<JPH::CharacterVirtual> Character;
    JPH::RefConst<JPH::Shape> StandingShape;
    JPH::RefConst<JPH::Shape> CrouchingShape;

    core::WorldPosition64 LastPosition{};
    core::Quat LastRotation{1.0f, 0.0f, 0.0f, 0.0f};

    bool AppliedCrouchShape = false;
    bool RegisteredInVsCharacter = false;
};

struct TrackedRagdollRecord {
    world::EntityId Entity{};
    u32 GroupId = 1u;
    RagdollComponent AppliedRagdoll{};
    core::Quat HipsTPoseModelRotation{1.0f, 0.0f, 0.0f, 0.0f};
    JPH::Ref<JPH::Ragdoll> RagdollInstance;
    std::array<RagdollLimbPose, RagdollLimbCount> LimbPoses{};

    [[nodiscard]] const RagdollLimbPose& HipsPose() const noexcept {
        return LimbPoses.front();
    }
};

// What a step leaves to the next one besides the bodies, characters and Jolt's own state. A snapshot copies all of it.
struct CarriedStepState {
    u32 NextCharacterId = 1u;
    u32 NextRagdollGroupId = 1u;
    std::vector<CollisionMessage> LastContacts;
    f32 TickDeltaSec = static_cast<f32>(core::DefaultFixedTickSec);
    u64 StepsExecuted = 0;
};

struct JoltSimulationState {
    core::JobPool* Jobs = nullptr;
    asset::AssetManager* Assets = nullptr;
    SyncedWorld Synced;
    CarriedStepState Carried;
    std::set<std::string, std::less<>> WarnedColliderMeshes;
    std::set<world::EntityId> WarnedMovedByOthers;
    std::map<world::EntityId, core::Vec3> StartedRagdolls;

    std::array<JPH::RefConst<SurfacePhysicsMaterial>, static_cast<usize>(SurfaceType::Count)> JoltMaterials{};
    JPH::RefConst<JPH::Shape> EmptyCharacterShape;

    BroadPhaseLayerMap BroadPhaseLayers;
    ObjectVsBroadPhaseFilter ObjectVsBroadPhaseLayerFilterInstance;
    ObjectLayerPairCollisionFilter ObjectPairFilter;
    WorldContactListener ContactCollector;
    CharacterPushContactListener CharacterPushListener;
    JPH::CharacterVsCharacterCollisionSimple CharacterVsCharacter;

    explicit JoltSimulationState(const CompiledPhysicsLayers* InCompiledLayers) noexcept
        : ObjectVsBroadPhaseLayerFilterInstance(InCompiledLayers)
        , ObjectPairFilter(InCompiledLayers) {}

    std::unique_ptr<JPH::TempAllocator> TempAllocator;
    JoltJobSystemAdapter JobAdapter;
    JPH::PhysicsSystem JoltSystem;

    std::map<world::EntityId, TrackedBodyRecord> BodiesByEntity;
    std::map<world::EntityId, std::unique_ptr<TrackedCharacterRecord>> CharactersByEntity;
    std::map<world::EntityId, std::unique_ptr<TrackedRagdollRecord>> RagdollsByEntity;

    f64 LastStepDurationMs = 0.0;
    bool WarnedBodyCapacity = false;
    bool WarnedOutOfBodies = false;
    u32 WarnedUpdateErrors = 0;

    [[nodiscard]] SurfaceType ResolveSubShapeSurface(const JPH::Body& Body, const JPH::SubShapeID& SubShapeId) const;
    [[nodiscard]] JPH::BodyID FindBodyId(world::EntityId Entity) const noexcept;
};

struct PhysicsWorld::ImplState {
    explicit ImplState(const PhysicsWorldConfig& InConfig)
        : Config(InConfig) {}

    const PhysicsWorldConfig Config;
    SurfaceMaterialsTuningParams Surfaces{};
    u64 SurfacesRevision = 0;
    PhysicsLayersTuningParams LayerTuning{};
    CompiledPhysicsLayers CompiledLayers = CompiledPhysicsLayers::Compile(PhysicsLayersTuningParams{});
    u64 LayersRevision = 0;
    mutable std::mutex WarnedLayersMutex;
    mutable std::unordered_set<core::StringId, core::StringIdHasher> WarnedUnknownLayers;
    std::unique_ptr<JoltSimulationState> Sim;

    // An unknown layer is the default one for a body and no layer for a query mask; each name is logged once.
    [[nodiscard]] u8 ResolveLayerIndex(core::StringId Layer) const;
    [[nodiscard]] u32 ResolveLayerBit(core::StringId Layer) const;

private:
    [[nodiscard]] std::optional<u8> FindLayerOrWarn(core::StringId Layer, std::string_view Consequence) const;
};

void RemoveBody(JoltSimulationState& Sim, const TrackedBodyRecord& Record);

[[nodiscard]] SurfaceType ExtractMaterialSurface(const JPH::PhysicsMaterial* Material) noexcept;

// The Jolt settings of a body made for a Collider entity: the same when it is first made and when a snapshot restore
// makes it again with its old Jolt id.
[[nodiscard]] JPH::BodyCreationSettings MakeStandaloneBodySettings(
    const JPH::RefConst<JPH::Shape>& Shape,
    world::EntityId Entity,
    const core::WorldPosition64& Position,
    const core::Quat& Rotation,
    const AppliedBodySettings& Applied,
    u8 LayerIndex,
    bool IsSensor
);

void DestroyTrackedCharacter(JoltSimulationState& Sim, world::EntityId Entity);
void DestroyAllTrackedCharacters(JoltSimulationState& Sim);
// Makes the Jolt character of a record a snapshot saved, with the ids it had.
[[nodiscard]] bool RecreateTrackedCharacter(
    JoltSimulationState& Sim,
    const TrackedCharacterRecord& Saved,
    JPH::CharacterID Id,
    JPH::BodyID InnerBodyId
);
using CharacterSourceWorld = world::SystemWorld<
    world::Reads<
        world::TransformComponent,
        CharacterControllerComponent,
        CharacterControllerRuntimeComponent,
        CharacterExternalControlComponent>,
    world::Writes<>>;
void SyncCharactersFromWorld(JoltSimulationState& Sim, CharacterSourceWorld TargetWorld);
using CharacterStepWorld = world::SystemWorld<
    world::Reads<
        world::TransformComponent,
        CharacterControllerComponent,
        CharacterMoveInputComponent,
        CharacterExternalControlComponent,
        RagdollRuntimeComponent>,
    world::Writes<CharacterControllerRuntimeComponent>,
    world::Sends<>,
    world::
        Takes<CharacterJumpRequest, CharacterLaunchRequest, CharacterRootMotionRequest, CharacterAnimationTurnRequest>>;
// Current: the Transform that physics is about to write again; Last: what it wrote there before.
void WarnIfMovedByOthers(
    JoltSimulationState& Sim,
    world::EntityId Entity,
    const world::TransformComponent& Current,
    const core::WorldPosition64& LastPosition,
    const core::Quat& LastRotation
);
void StepCharacters(
    PhysicsWorld::ImplState& State,
    JoltSimulationState& Sim,
    CharacterStepWorld TargetWorld,
    f32 DeltaSec
);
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
[[nodiscard]] core::Json InspectCharacters(const JoltSimulationState& Sim, const world::World& TargetWorld);

void SetTrackedCharacterPresence(JoltSimulationState& Sim, world::EntityId Entity, bool ActiveInWorld);
void TeleportTrackedCharacter(
    JoltSimulationState& Sim,
    world::EntityId Entity,
    const core::WorldPosition64& Position,
    const core::Quat& Rotation
);

void DestroyTrackedRagdoll(JoltSimulationState& Sim, world::EntityId Entity);
void DestroyAllTrackedRagdolls(JoltSimulationState& Sim);
using RagdollSourceWorld = world::SystemWorld<
    world::Reads<CharacterControllerComponent, RagdollComponent>,
    world::Writes<world::TransformComponent, CharacterControllerRuntimeComponent, RagdollRuntimeComponent>,
    world::Sends<>,
    world::Takes<RagdollRecoverRequest>>;
void SyncRagdollsFromWorld(
    PhysicsWorld& Physics,
    JoltSimulationState& Sim,
    RagdollSourceWorld TargetWorld,
    f32 FixedDeltaSec
);
void SyncRagdollsToWorld(
    PhysicsWorld& Physics,
    JoltSimulationState& Sim,
    RagdollRecoveryWorld TargetWorld,
    f32 FixedDeltaSec
);
void EmitRagdollDebugDraw(
    const JoltSimulationState& Sim,
    PhysicsDebugDrawWorld TargetWorld,
    world::DebugDrawBuffer& OutDebugDraw,
    const core::WorldPosition64& ViewOrigin,
    const PhysicsDebugDrawSettings& Settings
);
[[nodiscard]] core::Json InspectRagdolls(const JoltSimulationState& Sim, const world::World& TargetWorld);

}  // namespace plana::physics
