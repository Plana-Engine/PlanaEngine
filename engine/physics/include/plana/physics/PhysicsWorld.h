#pragma once

#include <memory>
#include <span>
#include <string_view>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/physics/PhysicsTypes.h"
#include "plana/physics/RagdollComponents.h"
#include "plana/physics/SurfaceType.h"
#include "plana/world/Components.h"
#include "plana/world/SystemWorldFwd.h"

namespace plana::asset {
class AssetManager;
}

namespace plana::core {
class JobSystem;
}

namespace plana::world {
class DebugDrawBuffer;
class World;
}  // namespace plana::world

namespace plana::physics {

struct PhysicsDebugDrawSettings {
    bool DrawColliders = false;
    bool DrawContacts = false;
    bool DrawVelocities = false;
    f64 MaxDistance = 150.0;
};

using PhysicsDebugDrawWorld = world::SystemWorld<
    world::Reads<
        world::TransformComponent,
        ColliderComponent,
        SensorComponent,
        RigidBodyComponent,
        RigidBodyRuntimeComponent,
        CharacterControllerComponent,
        CharacterControllerRuntimeComponent,
        CharacterExternalControlComponent>,
    world::Writes<>>;

using RagdollActivationWorld =
    world::SystemWorld<world::Reads<world::TransformComponent, RagdollComponent>, world::Writes<>>;

using PhysicsSourceWorld = world::SystemWorld<
    world::Reads<
        RigidBodyComponent,
        LockedAxesComponent,
        ColliderComponent,
        SensorComponent,
        CharacterControllerComponent,
        CharacterExternalControlComponent,
        RagdollComponent,
        SurfaceMaterialsTuningParams,
        PhysicsLayersTuningParams>,
    world::Writes<
        world::TransformComponent,
        RigidBodyRuntimeComponent,
        CharacterControllerRuntimeComponent,
        RagdollRuntimeComponent>,
    world::Sends<>,
    world::Takes<TeleportRequest, SetBodyVelocityRequest, RagdollRecoverRequest>>;
using PhysicsStepWorld = world::SystemWorld<
    world::Reads<
        world::TransformComponent,
        CharacterControllerComponent,
        CharacterMoveInputComponent,
        CharacterExternalControlComponent,
        RagdollComponent,
        RagdollRuntimeComponent,
        SensorComponent>,
    world::Writes<
        CharacterControllerRuntimeComponent,
        SensorRuntimeComponent,
        CollisionMessage,
        SensorEnteredMessage,
        SensorExitedMessage>,
    world::Sends<>,
    world::Takes<
        BodyImpulseRequest,
        BodyBuoyancyRequest,
        CharacterJumpRequest,
        CharacterLaunchRequest,
        CharacterRootMotionRequest,
        CharacterAnimationTurnRequest>>;
using PhysicsResultWorld = world::SystemWorld<
    world::Reads<CharacterControllerComponent, CharacterExternalControlComponent, RagdollComponent>,
    world::Writes<
        world::TransformComponent,
        RigidBodyRuntimeComponent,
        CharacterControllerRuntimeComponent,
        RagdollRuntimeComponent>>;
using RagdollRecoveryWorld = world::SystemWorld<
    world::Reads<CharacterControllerComponent, RagdollComponent>,
    world::Writes<world::TransformComponent, CharacterControllerRuntimeComponent, RagdollRuntimeComponent>>;

// The physics state between two ticks, kept with a World snapshot to rewind play: every body (with its Jolt id),
// Jolt's own simulation state and each character's.
class PhysicsSnapshot {
public:
    PhysicsSnapshot();
    PhysicsSnapshot(PhysicsSnapshot&&) noexcept;
    PhysicsSnapshot& operator=(PhysicsSnapshot&&) noexcept;
    PhysicsSnapshot(const PhysicsSnapshot&) = delete;
    PhysicsSnapshot& operator=(const PhysicsSnapshot&) = delete;
    ~PhysicsSnapshot();

    struct Data;

private:
    friend class PhysicsWorld;
    std::unique_ptr<Data> Saved;
};

struct BodyBounds {
    core::WorldPosition64 Center{};
    core::Vec3 HalfExtentsM{0.0f, 0.0f, 0.0f};
    core::Vec3 LinearVelocityMps{0.0f, 0.0f, 0.0f};
};

class PhysicsWorld {
public:
    static constexpr std::string_view ServiceName = "PhysicsWorld";

    PhysicsWorld();
    ~PhysicsWorld();

    PhysicsWorld(const PhysicsWorld&) = delete;
    PhysicsWorld& operator=(const PhysicsWorld&) = delete;

    static void RegisterComponents(world::World& TargetWorld);

    void Initialize(
        core::JobSystem& InJobSystem,
        asset::AssetManager* InAssetManager = nullptr,
        const PhysicsWorldConfig& InConfig = {}
    );
    void Shutdown();

    [[nodiscard]] bool IsInitialized() const noexcept;
    [[nodiscard]] static constexpr bool IsDoublePrecision() noexcept {
        return true;
    }

    void ResetSimulationState();

    // Refused while a ragdoll is simulated (its bodies can't be made again with the same Jolt ids).
    [[nodiscard]] core::Result<PhysicsSnapshot> CaptureSnapshot() const;
    // Makes the bodies and characters what they were (removing later ones, making removed ones again with their Jolt
    // ids), then restores Jolt's state and each character's. A refusal leaves the physics partly restored.
    [[nodiscard]] core::Result<void> RestoreSnapshot(const PhysicsSnapshot& Snapshot);

    [[nodiscard]] bool ActivateRagdoll(
        RagdollActivationWorld TargetWorld,
        world::EntityId Entity,
        const asset::HumanoidAvatarData* Avatar,
        std::span<const core::Mat4> ModelSpaceMatrices,
        const core::Vec3& InheritedVelocity,
        const core::Vec3& InitialImpulseNs = core::Vec3{0.0f, 0.0f, 0.0f}
    );
    [[nodiscard]] std::span<const RagdollLimbPose> FindRagdollLimbPoses(world::EntityId Entity) const noexcept;

    void SyncFromWorld(PhysicsSourceWorld TargetWorld, f32 FixedDeltaSec);

    void Step(PhysicsStepWorld TargetWorld, f32 FixedDeltaSec);

    void SyncToWorld(PhysicsResultWorld TargetWorld);

    [[nodiscard]] u32 LayerBit(core::StringId Layer) const;
    [[nodiscard]] u32 LayerMask(std::initializer_list<core::StringId> Layers) const;
    [[nodiscard]] u32 LayerMask(std::span<const core::StringId> Layers) const;
    [[nodiscard]] u32 WallLayerMask() const noexcept;

    [[nodiscard]] RaycastHit RaycastClosest(const RaycastQuery& Query) const;
    [[nodiscard]] std::vector<RaycastHit> RaycastAll(const RaycastQuery& Query) const;
    [[nodiscard]] SweepHit SweepSphereClosest(const SphereSweepQuery& Query) const;
    [[nodiscard]] std::vector<SweepHit> SweepSphereAll(const SphereSweepQuery& Query) const;
    [[nodiscard]] SweepHit SweepCapsuleClosest(const CapsuleSweepQuery& Query) const;
    [[nodiscard]] std::vector<SweepHit> SweepCapsuleAll(const CapsuleSweepQuery& Query) const;
    [[nodiscard]] std::vector<OverlapHit> OverlapSphere(const SphereOverlapQuery& Query) const;
    [[nodiscard]] std::vector<OverlapHit> OverlapBox(const BoxOverlapQuery& Query) const;
    [[nodiscard]] std::vector<OverlapHit> OverlapCapsule(const CapsuleOverlapQuery& Query) const;
    // On the entity's body, or From itself inside a solid one. None while the entity has no body.
    [[nodiscard]] std::optional<core::WorldPosition64> FindClosestPoint(
        world::EntityId Entity,
        const core::WorldPosition64& From
    ) const;
    [[nodiscard]] NavigationGeometry CollectNavigationGeometry() const;

    void AddImpulse(world::EntityId Entity, const core::Vec3& ImpulseNs);
    [[nodiscard]] core::Vec3 GetLinearVelocity(world::EntityId Entity) const;
    [[nodiscard]] bool IsBodyActive(world::EntityId Entity) const;
    // Replaces what Out holds: one for each limb of an active ragdoll, hips first, none for an entity without a body.
    void FindBodyBounds(world::EntityId Entity, std::vector<BodyBounds>& Out) const;

    void EmitDebugDraw(
        PhysicsDebugDrawWorld TargetWorld,
        world::DebugDrawBuffer& OutDebugDraw,
        const core::WorldPosition64& ViewOrigin,
        const PhysicsDebugDrawSettings& Settings
    ) const;

    [[nodiscard]] u32 GetActiveBodyCount() const noexcept;
    [[nodiscard]] u32 GetTotalBodyCount() const noexcept;

    [[nodiscard]] core::Json Inspect(const world::World& TargetWorld) const;
    [[nodiscard]] core::Json InspectEntity(const world::World& TargetWorld, world::EntityId Entity) const;

    struct ImplState;

private:
    void CreateSimulationState(core::JobSystem& InJobSystem, asset::AssetManager* InAssetManager);
    void DestroyAllBodies();

    std::unique_ptr<ImplState> Impl;
};

[[nodiscard]] bool TransformMovedByPhysics(const world::World& TargetWorld, world::EntityId Entity);

void TeleportToEditedTransform(world::World& TargetWorld, world::EntityId Entity);

}  // namespace plana::physics
