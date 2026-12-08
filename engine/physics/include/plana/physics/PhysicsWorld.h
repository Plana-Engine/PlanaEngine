#pragma once

#include <memory>
#include <nlohmann/json_fwd.hpp>
#include <span>
#include <vector>

#include "plana/core/Math.h"
#include "plana/core/Types.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsTypes.h"
#include "plana/physics/RagdollComponents.h"
#include "plana/physics/SurfaceType.h"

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
    bool DrawConstraints = false;
    f64 MaxDistance = 150.0;
};

// Instance-owned Jolt double-precision (JPH_DOUBLE_PRECISION) simulation world.
// Zero <Jolt/...> headers are exposed in public headers; multiple PhysicsWorld instances can run
// concurrently inside a single process for multi-instance netcode and deterministic verification.
class PhysicsWorld {
public:
    PhysicsWorld();
    ~PhysicsWorld();

    PhysicsWorld(const PhysicsWorld&) = delete;
    PhysicsWorld& operator=(const PhysicsWorld&) = delete;

    static void RegisterComponents(world::World& TargetWorld);

    [[nodiscard]] bool Initialize(
        core::JobSystem& InJobSystem,
        asset::AssetManager* InAssetManager = nullptr,
        const PhysicsWorldConfig& InConfig = {}
    );
    void Shutdown();

    [[nodiscard]] bool IsInitialized() const noexcept;
    [[nodiscard]] static constexpr bool IsDoublePrecision() noexcept {
        return true;
    }

    // Resets all Jolt bodies, characters, ragdolls and contact queues while keeping configuration. The Jolt
    // system is rebuilt, so the next scene simulates exactly as it would in a freshly initialized world.
    void ResetSimulationState();

    // Binds entity destruction listener on TargetWorld so destroyed entities immediately release
    // their Jolt bodies/constraints/characters.
    void BindWorldLifecycle(world::World& TargetWorld);

    void SetGravity(const core::Vec3& Gravity);

    [[nodiscard]] SurfaceMaterialTable& GetSurfaceMaterialTable() noexcept;
    [[nodiscard]] const SurfaceMaterialTable& GetSurfaceMaterialTable() const noexcept;

    [[nodiscard]] CharacterTuningStore& GetCharacterTuning() noexcept;
    [[nodiscard]] const CharacterTuningStore& GetCharacterTuning() const noexcept;

    [[nodiscard]] RagdollTuningStore& GetRagdollTuning() noexcept;
    [[nodiscard]] const RagdollTuningStore& GetRagdollTuning() const noexcept;

    // Humanoid Jolt Ragdoll activation, recovery transition, and live world-space limb query.
    [[nodiscard]] bool ActivateRagdoll(
        world::World& TargetWorld,
        world::EntityId Entity,
        const asset::HumanoidAvatarData* Avatar,
        std::span<const core::Mat4> ModelSpaceMatrices,
        const core::Vec3& InheritedVelocity,
        const core::Vec3& InitialImpulseNs = core::Vec3{0.0f, 0.0f, 0.0f}
    );
    [[nodiscard]] bool DeactivateRagdollToRecovery(world::World& TargetWorld, world::EntityId Entity);
    [[nodiscard]] std::span<const RagdollLimbPose> FindRagdollLimbPoses(world::EntityId Entity) const noexcept;

    // SystemStage::PrePhysics: Synchronizes ECS RigidBody/Collider/Character/Ragdoll mutations into
    // Jolt in deterministic ascending EntityId order.
    void SyncFromWorld(world::World& TargetWorld, f64 FixedDeltaSec);

    // SystemStage::Physics: Advances Jolt simulation, characters and ragdolls by FixedDeltaSec.
    void Step(world::World& TargetWorld, f64 FixedDeltaSec);

    // SystemStage::TransformSync: Copies 64-bit RVec3/Quat transforms and velocities back to ECS.
    void SyncToWorld(world::World& TargetWorld);

    // Queries
    [[nodiscard]] RaycastHit RaycastClosest(const RaycastQuery& Query) const;
    [[nodiscard]] std::vector<RaycastHit> RaycastAll(const RaycastQuery& Query) const;
    [[nodiscard]] SweepHit SweepSphereClosest(const SphereSweepQuery& Query) const;
    [[nodiscard]] SweepHit SweepCapsuleClosest(const CapsuleSweepQuery& Query) const;

    // Impulse, force, velocity & character teleport helpers
    void AddImpulse(world::EntityId Entity, const core::Vec3& ImpulseNs);
    void AddImpulseAtPosition(world::EntityId Entity, const core::Vec3& ImpulseNs, const core::WorldPosition64& Point);
    void AddForce(world::EntityId Entity, const core::Vec3& ForceN, bool Activate = false);
    void SetLinearVelocity(world::EntityId Entity, const core::Vec3& LinearVelocityMps);
    void SetAngularVelocity(world::EntityId Entity, const core::Vec3& AngularVelocityRad);
    [[nodiscard]] core::Vec3 GetLinearVelocity(world::EntityId Entity) const;
    [[nodiscard]] core::Vec3 GetAngularVelocity(world::EntityId Entity) const;
    [[nodiscard]] bool IsBodyActive(world::EntityId Entity) const;
    void ActivateBody(world::EntityId Entity);
    void TeleportCharacter(
        world::EntityId Entity,
        const core::WorldPosition64& Position,
        const core::Quat& Rotation,
        bool ZeroVelocity = true
    );

    // Contacts and trigger overlaps of the last step (also written as CollisionMessage World messages).
    [[nodiscard]] usize GetLastStepContactCount() const noexcept;

    // Emits GPU-independent WorldPosition64 debug lines into DebugDrawBuffer (zero plana::render dep).
    void EmitDebugDraw(
        const world::World& TargetWorld,
        world::DebugDrawBuffer& OutDebugDraw,
        const core::WorldPosition64& ViewOrigin,
        const PhysicsDebugDrawSettings& Settings
    ) const;

    [[nodiscard]] u32 GetActiveBodyCount() const noexcept;
    [[nodiscard]] u32 GetTotalBodyCount() const noexcept;

    [[nodiscard]] nlohmann::json Inspect() const;
    [[nodiscard]] nlohmann::json InspectEntity(const world::World& TargetWorld, world::EntityId Entity) const;

    struct ImplState;

private:
    void CreateSimulationState(core::JobSystem& InJobSystem, asset::AssetManager* InAssetManager);
    void DestroyAllBodies();

    std::unique_ptr<ImplState> Impl;
};

// True when physics moves Entity and so owns its Transform (AGENTS.md rule `write-owner`): an enabled dynamic rigid
// body with an enabled collider, an enabled character not under ExternalControlActive, or an active ragdoll. Move such
// an entity with a TeleportRequest; any other entity's Transform belongs to whoever moves it.
[[nodiscard]] bool TransformMovedByPhysics(const world::World& TargetWorld, world::EntityId Entity);

// For editing tools that set an entity's Transform as scene data (agent entity_patch, undo): when physics moves
// Entity, sends a TeleportRequest to that Transform so the body follows the edit. Game code sends TeleportRequest.
void FollowEditedTransform(world::World& TargetWorld, world::EntityId Entity);

}  // namespace plana::physics
