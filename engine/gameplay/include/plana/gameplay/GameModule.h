#pragma once

#include <functional>
#include <nlohmann/json_fwd.hpp>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "plana/core/Random.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/platform/InputActionMap.h"
#include "plana/platform/InputFrame.h"
#include "plana/world/EntityRef.h"
#include "plana/world/ParticleSimulation.h"
#include "plana/world/SystemScheduler.h"

namespace plana::world {
class TuningDomainRegistry;
class World;
}  // namespace plana::world

namespace plana::gameplay {

// The fixed tick a game system runs in. Game systems run only on ticks that advance time: a paused tick (or a
// simulation speed of 0) skips them, so DeltaSec is always > 0 and no "am I paused?" check is needed.
struct GameStepInfo {
    u64 SimTick = 0;
    // Simulated seconds this tick advances: the fixed step times the simulation speed.
    f64 DeltaSec = 0.0;
    // Gameplay reads input only as named actions/axes (no raw keys; ARCHITECTURE.md 3.5). Never null.
    const platform::ResolvedInputActions* ResolvedInput = nullptr;
};

// The part of InputActionMap game code may use: register its own contexts and pick the active one. Input is read
// only through GameStepInfo::ResolvedInput; loading or saving bindings and evaluating frames stay with the engine.
class GameInputContexts {
public:
    GameInputContexts() = default;
    explicit GameInputContexts(platform::InputActionMap& InMap) noexcept
        : Map(&InMap) {}

    void RegisterContext(std::string Name, platform::InputContextBindings Bindings);
    [[nodiscard]] bool HasContext(std::string_view Name) const;
    void SetActiveContext(std::string_view Name);
    [[nodiscard]] std::string GetActiveContext() const;

private:
    platform::InputActionMap* Map = nullptr;
};

// The part of PhysicsWorld game code may use: scene queries, forces and velocities on its own bodies, character
// teleports and the last step's contacts, plus read-only tuning. Stepping, syncing, resetting, (re)initializing and
// shutting down the simulation, and editing tuning stores, stay with the engine, so a game system cannot run an
// extra physics step or wipe the simulation (ARCHITECTURE.md 3.5).
class GamePhysics {
public:
    GamePhysics() = default;
    explicit GamePhysics(physics::PhysicsWorld& InWorld) noexcept
        : World(&InWorld) {}

    [[nodiscard]] bool IsValid() const noexcept {
        return World != nullptr;
    }

    [[nodiscard]] physics::RaycastHit RaycastClosest(const physics::RaycastQuery& Query) const {
        return World->RaycastClosest(Query);
    }
    [[nodiscard]] std::vector<physics::RaycastHit> RaycastAll(const physics::RaycastQuery& Query) const {
        return World->RaycastAll(Query);
    }
    [[nodiscard]] physics::SweepHit SweepSphereClosest(const physics::SphereSweepQuery& Query) const {
        return World->SweepSphereClosest(Query);
    }
    [[nodiscard]] physics::SweepHit SweepCapsuleClosest(const physics::CapsuleSweepQuery& Query) const {
        return World->SweepCapsuleClosest(Query);
    }

    void AddImpulse(world::EntityId Entity, const core::Vec3& ImpulseNs) const {
        World->AddImpulse(Entity, ImpulseNs);
    }
    void AddImpulseAtPosition(
        world::EntityId Entity,
        const core::Vec3& ImpulseNs,
        const core::WorldPosition64& Point
    ) const {
        World->AddImpulseAtPosition(Entity, ImpulseNs, Point);
    }
    void AddForce(world::EntityId Entity, const core::Vec3& ForceN, bool Activate = false) const {
        World->AddForce(Entity, ForceN, Activate);
    }
    void SetLinearVelocity(world::EntityId Entity, const core::Vec3& LinearVelocityMps) const {
        World->SetLinearVelocity(Entity, LinearVelocityMps);
    }
    void SetAngularVelocity(world::EntityId Entity, const core::Vec3& AngularVelocityRad) const {
        World->SetAngularVelocity(Entity, AngularVelocityRad);
    }
    [[nodiscard]] core::Vec3 GetLinearVelocity(world::EntityId Entity) const {
        return World->GetLinearVelocity(Entity);
    }
    [[nodiscard]] core::Vec3 GetAngularVelocity(world::EntityId Entity) const {
        return World->GetAngularVelocity(Entity);
    }
    [[nodiscard]] bool IsBodyActive(world::EntityId Entity) const {
        return World->IsBodyActive(Entity);
    }
    void ActivateBody(world::EntityId Entity) const {
        World->ActivateBody(Entity);
    }
    // Moves the physics character only: set the entity's Transform to the same pose as well, or the next physics sync
    // reads the old Transform as an ECS teleport and puts the character back there.
    void TeleportCharacter(
        world::EntityId Entity,
        const core::WorldPosition64& Position,
        const core::Quat& Rotation,
        bool ZeroVelocity = true
    ) const {
        World->TeleportCharacter(Entity, Position, Rotation, ZeroVelocity);
    }
    [[nodiscard]] std::span<const physics::CollisionContactEvent> GetLastStepContacts() const noexcept {
        return World->GetLastStepContacts();
    }

    [[nodiscard]] const physics::SurfaceMaterialTable& GetSurfaces() const noexcept {
        return std::as_const(*World).GetSurfaces();
    }
    [[nodiscard]] const physics::VehicleTuningStore& GetVehicleTuning() const noexcept {
        return std::as_const(*World).GetVehicleTuning();
    }
    [[nodiscard]] const physics::CharacterTuningStore& GetCharacterTuning() const noexcept {
        return std::as_const(*World).GetCharacterTuning();
    }
    [[nodiscard]] const physics::RagdollTuningStore& GetRagdollTuning() const noexcept {
        return std::as_const(*World).GetRagdollTuning();
    }

private:
    physics::PhysicsWorld* World = nullptr;
};

// The part of the particle simulation game code may use: burst the effect on an entity (a muzzle flash on the gun) or
// play an effect file once at a place (debris where a ball hit). Particles are visual only, so game code never reads
// them back; the `.particle.json` file holds the look. Requests made in a fixed tick are picked up by the
// world.particles system of the same tick (Animation stage) and start on the next rendered frame with game time
// passing.
class GameParticles {
public:
    GameParticles() = default;
    explicit GameParticles(world::ParticleSimulation& InSimulation) noexcept
        : Simulation(&InSimulation) {}

    [[nodiscard]] bool IsValid() const noexcept {
        return Simulation != nullptr;
    }
    // One burst of every emitter of the ParticleEffect on this entity, at the entity along its local +Z.
    void Burst(const world::EntityRef& Effect) const {
        if (Simulation != nullptr && Effect.IsSet()) {
            Simulation->RequestBurst(Effect.Id);
        }
    }
    // Plays the effect file once at Position along Direction (zero = world +Z): one burst of every emitter, then
    // continuous emission for each emitter's duration. Parameters override the file's named parameters.
    void Play(
        std::string_view EffectPath,
        const core::WorldPosition64& Position,
        const core::Vec3& Direction,
        std::span<const world::ParticleParameterOverride> Parameters = {}
    ) const {
        if (Simulation != nullptr && !EffectPath.empty()) {
            Simulation->RequestPlay(
                world::ParticlePlayRequest{
                    .EffectPath = std::string(EffectPath),
                    .Position = Position,
                    .Direction = Direction,
                    .Parameters = {Parameters.begin(), Parameters.end()},
                }
            );
        }
    }

private:
    world::ParticleSimulation* Simulation = nullptr;
};

// Non-owning engine service view exposed to IGameModule without creating a reverse dependency on
// plana::runtime (respects VerifyModuleDag.cmake: gameplay -> core, platform, world, physics).
// No file system access: game state lives in components and Tuning, never in files the game writes itself.
struct GameModuleContext {
    world::World* ActiveWorld = nullptr;
    GamePhysics Physics{};
    GameInputContexts InputContexts{};
    GameParticles Particles{};
    world::TuningDomainRegistry* TuningRegistry = nullptr;
};

// Deterministic random numbers for game systems with no carried state, so replays, rewinds and every network peer
// draw the same values: the stream depends only on the world seed, the tick, the entity and Salt (pick a different
// Salt per use, e.g. a hash of "spawn_offset"). Never use <random>, std::rand or the clock in game code.
[[nodiscard]] core::RandomStream MakeTickRandom(
    const GameModuleContext& Context,
    const GameStepInfo& Step,
    const core::Uuid& Entity,
    u64 Salt = 0
) noexcept;

// Body of a game system: the module's engine service view and the current fixed tick.
using GameSystemFunction = std::function<void(GameModuleContext&, const GameStepInfo&)>;

// The fixed-tick stages of world::SystemStage. Per-frame stages (RenderSync, Render) are not here: game state
// changes only in fixed ticks and rendering only reads it (ARCHITECTURE.md 3.5).
enum class GameSystemStage : u8 {
    Input = 0,
    PrePhysics = 1,
    Physics = 2,
    TransformSync = 3,
    PostPhysics = 4,
    Animation = 5,
};

[[nodiscard]] world::SystemStage ToSystemStage(GameSystemStage Stage) noexcept;

struct GameSystemDescription {
    // "<project_name>.<system>", e.g. "first_person_sample.fire_projectiles" (project_name =
    // IGameModule::GetProjectName(), or GetName() for a module without a project).
    std::string Name{};
    GameSystemStage Stage = GameSystemStage::PrePhysics;
    // Same meaning as world::SystemDescription: ordering names and the components read/written by reflection name.
    std::vector<std::string> After{};
    std::vector<std::string> Before{};
    std::vector<std::string> Reads{};
    std::vector<std::string> Writes{};
    GameSystemFunction Run{};
};

// What IGameModule::OnRegisterSystems gets instead of the SystemScheduler: it can only add systems, only in
// fixed-tick stages and only under the module's own name prefix. Engine systems cannot be removed, disabled or
// replaced from game code. The runtime publishes GameModuleContext and GameStepInfo as World resources for each
// fixed tick of a world scene; a body is skipped when either is missing (demo scenes) or the tick is paused.
class GameSystemRegistrar {
public:
    GameSystemRegistrar(world::SystemScheduler& InSystems, std::string InNamePrefix);

    [[nodiscard]] bool Add(GameSystemDescription Description, std::string& OutError);

    // "<project_name>." that every system name must start with.
    [[nodiscard]] const std::string& GetNamePrefix() const noexcept {
        return NamePrefix;
    }

private:
    world::SystemScheduler* Systems = nullptr;
    std::string NamePrefix;
};

// Engine systems game systems order against (After/Before), per stage, in their default order:
//   Input:         runtime.player_character_input
//   PrePhysics:    runtime.root_motion_handoff -> runtime.ragdoll_activation -> world.kinematic_motion
//                  -> physics.sync_from_world
//   Physics:       physics.step
//   TransformSync: physics.sync_to_world -> world.sync_transforms
//   PostPhysics:   runtime.humanoid_post_physics -> runtime.camera_rig
//   Animation:          anim.step -> world.particles
// A game system without constraints runs after the stage's engine systems.

// Genre-agnostic title/sample gameplay module boundary statically linked by games/*
// and injected into plana::runtime::Runtime via RuntimeConfig::GameModule.
class IGameModule {
public:
    virtual ~IGameModule() = default;

    [[nodiscard]] virtual std::string_view GetName() const noexcept = 0;

    // The games/<name>/ project folder this module belongs to (plana_project.json "name"); its content/
    // folder is mounted as 'game://'. Empty: the module has no content of its own.
    [[nodiscard]] virtual std::string_view GetProjectName() const noexcept {
        return {};
    }

    // When true, Runtime skips its built-in PlayerControlled CharacterController input bridge so
    // the game module owns 100% of character input routing in its Input-stage systems.
    [[nodiscard]] virtual bool HandlesCharacterInput() const noexcept {
        return false;
    }

    // Called during Runtime::Initialize before initial scene deserialization.
    virtual void OnRegisterComponents(world::World& TargetWorld) {
        (void)TargetWorld;
    }

    // Called once after core engine subsystems and TuningDomainRegistry are initialized.
    [[nodiscard]] virtual bool OnInitialize(GameModuleContext& Context) {
        (void)Context;
        return true;
    }

    // Called after a scene finishes loading (initial or runtime LoadScene).
    virtual void OnSceneLoaded(GameModuleContext& Context) {
        (void)Context;
    }

    // Called once during Runtime::Initialize, after the engine systems are registered, to add the
    // module's systems (GameSystemRegistrar::Add). Returning false or an invalid schedule (unknown
    // After/Before names, cycles) fails Initialize.
    [[nodiscard]] virtual bool OnRegisterSystems(GameSystemRegistrar& Systems, std::string& OutError) {
        (void)Systems;
        (void)OutError;
        return true;
    }

    // Game-rule state for agents and tests (subsystem.inspect "game", sim.step observe): what the module
    // knows that components alone do not say, e.g. "player is driving", score, mission step. Called only
    // on request, never per frame. Must not change state. Default: an empty object.
    [[nodiscard]] virtual nlohmann::json Inspect(const GameModuleContext& Context) const;

    // Called during Runtime::Shutdown before engine subsystems tear down.
    virtual void OnShutdown(GameModuleContext& Context) {
        (void)Context;
    }
};

}  // namespace plana::gameplay
