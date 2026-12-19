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
    world::Takes<TeleportRequest, SetVelocityRequest, RagdollRecoverRequest>>;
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

// Instance-owned Jolt double-precision (JPH_DOUBLE_PRECISION) simulation world.
// Zero <Jolt/...> headers are exposed in public headers; multiple PhysicsWorld instances can run
// concurrently inside a single process for multi-instance netcode and deterministic verification.
class PhysicsWorld {
public:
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
    void SyncFromWorld(PhysicsSourceWorld TargetWorld, f32 FixedDeltaSec);

    // physics.step (SystemStage::Physics): Advances Jolt simulation, characters and ragdolls by FixedDeltaSec.
    void Step(PhysicsStepWorld TargetWorld, f32 FixedDeltaSec);

    void SyncToWorld(PhysicsResultWorld TargetWorld);

    [[nodiscard]] u32 LayerBit(core::StringId Layer) const;
    [[nodiscard]] u32 LayerMask(std::initializer_list<core::StringId> Layers) const;
    [[nodiscard]] u32 LayerMask(std::span<const core::StringId> Layers) const;

    [[nodiscard]] RaycastHit RaycastClosest(const RaycastQuery& Query) const;
    [[nodiscard]] std::vector<RaycastHit> RaycastAll(const RaycastQuery& Query) const;
    [[nodiscard]] SweepHit SweepSphereClosest(const SphereSweepQuery& Query) const;
    [[nodiscard]] std::vector<SweepHit> SweepSphereAll(const SphereSweepQuery& Query) const;
    [[nodiscard]] SweepHit SweepCapsuleClosest(const CapsuleSweepQuery& Query) const;
    [[nodiscard]] std::vector<SweepHit> SweepCapsuleAll(const CapsuleSweepQuery& Query) const;
    [[nodiscard]] std::vector<OverlapHit> OverlapSphere(const SphereOverlapQuery& Query) const;
    [[nodiscard]] std::vector<OverlapHit> OverlapBox(const BoxOverlapQuery& Query) const;
    [[nodiscard]] std::vector<OverlapHit> OverlapCapsule(const CapsuleOverlapQuery& Query) const;
    // The level a navigation mesh is built from: every static, non-sensor collider's triangles. Kinematic bodies
    // (doors, drawers) never count, so a closed door is walked through and an open one is not walked around.
    [[nodiscard]] std::vector<core::Vec3> CollectNavigationTriangles() const;

    void AddImpulse(world::EntityId Entity, const core::Vec3& ImpulseNs);
    void SetLinearVelocity(world::EntityId Entity, const core::Vec3& LinearVelocityMps);
    [[nodiscard]] core::Vec3 GetLinearVelocity(world::EntityId Entity) const;
    [[nodiscard]] core::Vec3 GetAngularVelocity(world::EntityId Entity) const;
    [[nodiscard]] bool IsBodyActive(world::EntityId Entity) const;
    void ActivateBody(world::EntityId Entity);

    [[nodiscard]] usize GetLastStepContactCount() const noexcept;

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

[[nodiscard]] bool TransformMovedByPhysics(const world::World& TargetWorld, world::EntityId Entity);

void FollowEditedTransform(world::World& TargetWorld, world::EntityId Entity);

}  // namespace plana::physics
