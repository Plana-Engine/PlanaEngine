#pragma once

#include <format>
#include <functional>
#include <nlohmann/json_fwd.hpp>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "plana/core/Random.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/platform/InputActionMap.h"
#include "plana/platform/InputFrame.h"
#include "plana/world/Components.h"
#include "plana/world/EntityRef.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/World.h"

namespace plana::world {
class TuningDomainRegistry;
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

// Non-owning engine service view exposed to IGameModule outside its systems (initialize, scene loaded, shutdown)
// without creating a reverse dependency on plana::runtime (respects VerifyModuleDag.cmake). It carries no World:
// game systems reach components only through their GameWorld, and Inspect reads a const World.
// No file system access: game state lives in components and Tuning, never in files the game writes itself.
struct GameModuleContext {
    GamePhysics Physics{};
    GameInputContexts InputContexts{};
    world::TuningDomainRegistry* TuningRegistry = nullptr;
};

// The components a game system declares (GameSystemRegistrar::Add): it reads Reads<...> and Writes<...> types and
// changes only Writes<...> types. The scheduler's Reads/Writes names come from these lists, so the declaration and
// the code cannot disagree.
template <world::ReflectableComponent... ComponentTypes>
struct Reads {};
template <world::ReflectableComponent... ComponentTypes>
struct Writes {};

template <typename ReadList, typename WriteList>
class GameWorld;

// What a game system body gets instead of the World: the components its Reads/Writes declare (a Reads type arrives
// const, so writing it does not compile; an undeclared type does not compile at all), entity lookups, requests to
// engine systems (World::SendRequest), the tick and the physics view.
template <typename... ReadTypes, typename... WriteTypes>
class GameWorld<Reads<ReadTypes...>, Writes<WriteTypes...>> {
public:
    template <typename ComponentType>
    static constexpr bool CanWrite = (std::is_same_v<ComponentType, WriteTypes> || ...);
    template <typename ComponentType>
    static constexpr bool CanRead = CanWrite<ComponentType> || (std::is_same_v<ComponentType, ReadTypes> || ...);
    // ComponentType& for a Writes type, const ComponentType& for a Reads type.
    template <typename ComponentType>
    using Access = std::conditional_t<CanWrite<ComponentType>, ComponentType&, const ComponentType&>;

    GameWorld(world::World& InTarget, const GameStepInfo& InStep, const GamePhysics& InPhysics) noexcept
        : Target(&InTarget)
        , StepInfo(&InStep)
        , PhysicsView(&InPhysics) {}

    [[nodiscard]] const GameStepInfo& Step() const noexcept {
        return *StepInfo;
    }
    [[nodiscard]] const GamePhysics& Physics() const noexcept {
        return *PhysicsView;
    }

    // Deterministic random numbers with no carried state, so replays, rewinds and every network peer draw the same
    // values: the stream depends only on the world seed, the tick, the entity and Salt (pick a different Salt per use,
    // e.g. a hash of "spawn_offset"). Never use <random>, std::rand or the clock in game code.
    [[nodiscard]] core::RandomStream MakeTickRandom(const core::Uuid& Entity, u64 Salt = 0) const noexcept {
        return core::RandomStream::FromKeys(
            {Target->GetDeterministicSeed(), StepInfo->SimTick, Entity.High, Entity.Low, Salt}
        );
    }

    // --- Entities ---
    [[nodiscard]] bool IsAlive(world::EntityId Entity) const noexcept {
        return Target->IsAlive(Entity);
    }
    [[nodiscard]] world::EntityId Resolve(const world::EntityRef& Ref) const noexcept {
        return Target->Resolve(Ref);
    }
    [[nodiscard]] world::EntityRef MakeRef(world::EntityId Entity) const noexcept {
        return Target->MakeRef(Entity);
    }
    [[nodiscard]] core::Uuid GetUuid(world::EntityId Entity) const noexcept {
        return Target->GetUuid(Entity);
    }
    // A new entity named Name (its Name component, so the system writes Name).
    [[nodiscard]] world::EntityId CreateEntity(std::string_view Name)
        requires CanWrite<world::NameComponent>
    {
        return Target->CreateEntity(Name);
    }
    // Destroyed with its children at the end of the stage (World::QueueDestroyEntity).
    void QueueDestroyEntity(world::EntityId Entity) {
        Target->QueueDestroyEntity(Entity);
    }

    // --- Components ---
    // nullptr when the entity is invalid, destroyed or has no such component.
    template <typename ComponentType>
        requires CanRead<ComponentType>
    [[nodiscard]] std::conditional_t<CanWrite<ComponentType>, ComponentType*, const ComponentType*> TryGet(
        world::EntityId Entity
    ) const noexcept {
        return Target->template TryGet<ComponentType>(Entity);
    }

    template <typename ComponentType, typename... Args>
        requires CanWrite<ComponentType>
    ComponentType& AddOrReplace(world::EntityId Entity, Args&&... InArgs) {
        return Target->template AddOrReplace<ComponentType>(Entity, std::forward<Args>(InArgs)...);
    }

    template <typename ComponentType>
        requires CanWrite<ComponentType>
    [[nodiscard]] bool Remove(world::EntityId Entity) {
        return Target->template Remove<ComponentType>(Entity);
    }

    // Every entity holding all ComponentTypes, in ascending EntityId order: Function(EntityId, Access<Types>...).
    // Entities cannot be created or destroyed inside (queue them, or collect and create after the loop).
    template <typename... ComponentTypes, typename FunctionType>
        requires(sizeof...(ComponentTypes) > 0 && (CanRead<ComponentTypes> && ...))
    void Each(FunctionType&& Function) {
        Target->template EachDeterministic<ComponentTypes...>(
            [&Function](world::EntityId Entity, ComponentTypes&... Components) {
                Function(Entity, static_cast<Access<ComponentTypes>>(Components)...);
            }
        );
    }

    // --- Requests ---
    // A one-shot command to the engine system that takes RequestType this tick (World::SendRequest).
    template <world::ReflectableRequest RequestType>
    void SendRequest(RequestType Request) {
        Target->SendRequest(std::move(Request));
    }

private:
    world::World* Target = nullptr;
    const GameStepInfo* StepInfo = nullptr;
    const GamePhysics* PhysicsView = nullptr;
};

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

// Name, stage and order of a game system; what it reads and writes is GameSystemRegistrar::Add's Reads/Writes.
struct GameSystemDescription {
    // "<project_name>.<system>", e.g. "first_person_sample.fire_projectiles" (project_name =
    // IGameModule::GetProjectName(), or GetName() for a module without a project).
    std::string Name{};
    GameSystemStage Stage = GameSystemStage::PrePhysics;
    // Same meaning as world::SystemDescription: names of systems that run earlier / later.
    std::vector<std::string> After{};
    std::vector<std::string> Before{};
};

// What IGameModule::OnRegisterSystems gets instead of the SystemScheduler: it can only add systems, only in
// fixed-tick stages and only under the module's own name prefix. Engine systems cannot be removed, disabled or
// replaced from game code. A body runs only on ticks that advance time, with the World of that tick:
//   using GoalWorld = GameWorld<Reads<CourseGoalComponent>, Writes<CourseRunnerComponent>>;
//   void RecordFinishedRunners(GoalWorld& World);
//   Systems.Add<GoalWorld>(Description, RecordFinishedRunners, OutError);
class GameSystemRegistrar {
public:
    GameSystemRegistrar(world::SystemScheduler& InSystems, std::string InNamePrefix);

    template <typename GameWorldType>
    [[nodiscard]] bool Add(
        GameSystemDescription Description,
        std::function<void(GameWorldType&)> Run,
        std::string& OutError
    ) {
        if (!Run) {
            OutError = std::format("game system '{}' has no Run function", Description.Name);
            return false;
        }
        return AddErased(
            std::move(Description),
            Declared<GameWorldType>::ReadNames(),
            Declared<GameWorldType>::WriteNames(),
            [Body = std::move(Run)](world::World& Target, const GameStepInfo& Step, const GamePhysics& Physics) {
                GameWorldType View(Target, Step, Physics);
                Body(View);
            },
            OutError
        );
    }

private:
    template <typename GameWorldType>
    struct Declared;
    template <typename... ReadTypes, typename... WriteTypes>
    struct Declared<GameWorld<Reads<ReadTypes...>, Writes<WriteTypes...>>> {
        [[nodiscard]] static std::vector<std::string> ReadNames() {
            return {ReadTypes::DescribeType().Name...};
        }
        [[nodiscard]] static std::vector<std::string> WriteNames() {
            return {WriteTypes::DescribeType().Name...};
        }
    };

    using ErasedRun = std::function<void(world::World&, const GameStepInfo&, const GamePhysics&)>;
    [[nodiscard]] bool AddErased(
        GameSystemDescription Description,
        std::vector<std::string> ReadNames,
        std::vector<std::string> WriteNames,
        ErasedRun Run,
        std::string& OutError
    );

    world::SystemScheduler* Systems = nullptr;
    std::string NamePrefix;  // "<project_name>." that every system name must start with.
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
    // on request, never per frame; the World is read-only. Default: an empty object.
    [[nodiscard]] virtual nlohmann::json Inspect(const world::World& SourceWorld) const;

    // Called during Runtime::Shutdown before engine subsystems tear down.
    virtual void OnShutdown(GameModuleContext& Context) {
        (void)Context;
    }
};

}  // namespace plana::gameplay
