#pragma once

#include <memory>
#include <span>
#include <string_view>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Math.h"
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
    bool DrawConstraints = false;
    f64 MaxDistance = 150.0;
};

// What PhysicsWorld::EmitDebugDraw reads: the colliders and characters it draws.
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

// What PhysicsWorld::ActivateRagdoll reads: where the entity is and its ragdoll settings.
using RagdollActivationWorld =
    world::SystemWorld<world::Reads<world::TransformComponent, RagdollComponent>, world::Writes<>>;

// What PhysicsWorld::SyncFromWorld (physics.sync_from_world) reads and writes: bodies, characters and ragdolls follow
// their components, and teleports, velocities and get-up requests reach them.
using PhysicsSourceWorld = world::SystemWorld<
    world::Reads<
        RigidBodyComponent,
        LockedAxesComponent,
        ColliderComponent,
        SensorComponent,
        CharacterControllerComponent,
        CharacterExternalControlComponent,
        RagdollComponent,
        SurfaceMaterialsTuningParams>,
    world::Writes<
        world::TransformComponent,
        RigidBodyRuntimeComponent,
        CharacterControllerRuntimeComponent,
        RagdollRuntimeComponent>,
    world::Sends<>,
    world::Takes<TeleportRequest, SetVelocityRequest, RagdollRecoverRequest>>;
// What PhysicsWorld::Step (physics.step) reads and writes: characters move as asked, the step's contacts become
// CollisionMessages and what came into or left each sensor Sensor*Messages.
using PhysicsStepWorld = world::SystemWorld<
    world::Reads<
        world::TransformComponent,
        CharacterControllerComponent,
        CharacterMoveInputComponent,
        CharacterExternalControlComponent,
        RagdollComponent,
        SensorComponent>,
    world::Writes<
        CharacterControllerRuntimeComponent,
        RagdollRuntimeComponent,
        SensorRuntimeComponent,
        CollisionMessage,
        SensorEnteredMessage,
        SensorExitedMessage>,
    world::Sends<>,
    world::Takes<BodyImpulseRequest, CharacterJumpRequest, CharacterRootMotionRequest, CharacterAnimationTurnRequest>>;
// What PhysicsWorld::SyncToWorld (physics.sync_to_world) reads and writes: where the step left bodies, characters and
// ragdolls goes back into their Transform and runtime components.
using PhysicsResultWorld = world::SystemWorld<
    world::Reads<CharacterControllerComponent, CharacterExternalControlComponent, RagdollComponent>,
    world::Writes<
        world::TransformComponent,
        RigidBodyRuntimeComponent,
        CharacterControllerRuntimeComponent,
        RagdollRuntimeComponent>>;
// What a ragdoll touches while it settles and gets up (PhysicsWorld::DeactivateRagdollToRecovery).
using RagdollRecoveryWorld = world::SystemWorld<
    world::Reads<CharacterControllerComponent, RagdollComponent>,
    world::Writes<world::TransformComponent, CharacterControllerRuntimeComponent, RagdollRuntimeComponent>>;

// Instance-owned Jolt double-precision (JPH_DOUBLE_PRECISION) simulation world.
// Zero <Jolt/...> headers are exposed in public headers; multiple PhysicsWorld instances can run
// concurrently inside a single process for multi-instance netcode and deterministic verification.
class PhysicsWorld {
public:
    // An engine service (plana/world/EngineService.h): systems declare it in their view to call it.
    static constexpr std::string_view ServiceName = "PhysicsWorld";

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

    // Humanoid Jolt Ragdoll activation (character.ragdoll_activation, from the animated pose), recovery transition, and
    // live world-space limb query. A character's CharacterControllerRuntime follows the activation in the next
    // physics.sync_from_world (state Ragdoll, the inherited velocity).
    [[nodiscard]] bool ActivateRagdoll(
        RagdollActivationWorld TargetWorld,
        world::EntityId Entity,
        const asset::HumanoidAvatarData* Avatar,
        std::span<const core::Mat4> ModelSpaceMatrices,
        const core::Vec3& InheritedVelocity,
        const core::Vec3& InitialImpulseNs = core::Vec3{0.0f, 0.0f, 0.0f}
    );
    [[nodiscard]] bool DeactivateRagdollToRecovery(RagdollRecoveryWorld TargetWorld, world::EntityId Entity);
    [[nodiscard]] std::span<const RagdollLimbPose> FindRagdollLimbPoses(world::EntityId Entity) const noexcept;

    // physics.sync_from_world (SystemStage::PrePhysics): Synchronizes ECS RigidBody/Collider/Character/Ragdoll
    // mutations into Jolt in deterministic ascending EntityId order.
    void SyncFromWorld(PhysicsSourceWorld TargetWorld, f64 FixedDeltaSec);

    // physics.step (SystemStage::Physics): Advances Jolt simulation, characters and ragdolls by FixedDeltaSec.
    void Step(PhysicsStepWorld TargetWorld, f64 FixedDeltaSec);

    // physics.sync_to_world (SystemStage::TransformSync): Copies 64-bit RVec3/Quat transforms and velocities back to
    // ECS.
    void SyncToWorld(PhysicsResultWorld TargetWorld);

    // Queries
    [[nodiscard]] RaycastHit RaycastClosest(const RaycastQuery& Query) const;
    [[nodiscard]] std::vector<RaycastHit> RaycastAll(const RaycastQuery& Query) const;
    [[nodiscard]] SweepHit SweepSphereClosest(const SphereSweepQuery& Query) const;
    [[nodiscard]] SweepHit SweepCapsuleClosest(const CapsuleSweepQuery& Query) const;
    // The world-space triangles of the level a navigation mesh is built from (three positions per triangle,
    // counter-clockwise seen from outside), in entity order: every static collider that is not a sensor, and every
    // kinematic one resting away from where it was created (an open door, so agents walk around its leaf). A kinematic
    // body still where it started (a closed door) or moving is left out, and so are dynamic bodies.
    [[nodiscard]] std::vector<core::Vec3> CollectNavigationTriangles() const;
    // Changes whenever CollectNavigationTriangles would give something else, so a navigation mesh is rebuilt only then.
    [[nodiscard]] u64 GetNavigationGeometryVersion() const noexcept;

    // Impulse, force and velocity helpers
    void AddImpulse(world::EntityId Entity, const core::Vec3& ImpulseNs);
    void SetLinearVelocity(world::EntityId Entity, const core::Vec3& LinearVelocityMps);
    [[nodiscard]] core::Vec3 GetLinearVelocity(world::EntityId Entity) const;
    [[nodiscard]] core::Vec3 GetAngularVelocity(world::EntityId Entity) const;
    [[nodiscard]] bool IsBodyActive(world::EntityId Entity) const;
    void ActivateBody(world::EntityId Entity);

    // Contacts and trigger overlaps of the last step (also written as CollisionMessage World messages).
    [[nodiscard]] usize GetLastStepContactCount() const noexcept;

    // Emits GPU-independent WorldPosition64 debug lines into DebugDrawBuffer (zero plana::render dep).
    void EmitDebugDraw(
        PhysicsDebugDrawWorld TargetWorld,
        world::DebugDrawBuffer& OutDebugDraw,
        const core::WorldPosition64& ViewOrigin,
        const PhysicsDebugDrawSettings& Settings
    ) const;

    [[nodiscard]] u32 GetActiveBodyCount() const noexcept;
    [[nodiscard]] u32 GetTotalBodyCount() const noexcept;

    [[nodiscard]] core::Json Inspect() const;
    [[nodiscard]] core::Json InspectEntity(const world::World& TargetWorld, world::EntityId Entity) const;

    struct ImplState;

private:
    void CreateSimulationState(core::JobSystem& InJobSystem, asset::AssetManager* InAssetManager);
    void DestroyAllBodies();

    std::unique_ptr<ImplState> Impl;
};

// True when physics moves Entity and so owns its Transform (AGENTS.md rule `write-owner`): an enabled dynamic rigid
// body with an enabled collider, an enabled character without CharacterExternalControl, or an active ragdoll. Move such
// an entity with a TeleportRequest; any other entity's Transform belongs to whoever moves it.
[[nodiscard]] bool TransformMovedByPhysics(const world::World& TargetWorld, world::EntityId Entity);

// For editing tools that set an entity's Transform as scene data (agent entity_patch, undo): when physics moves
// Entity, sends a TeleportRequest to that Transform so the body follows the edit. Game code sends TeleportRequest.
void FollowEditedTransform(world::World& TargetWorld, world::EntityId Entity);

}  // namespace plana::physics
