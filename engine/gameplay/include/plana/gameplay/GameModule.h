#pragma once

#include <algorithm>
#include <format>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "plana/core/Assert.h"
#include "plana/core/Json.h"
#include "plana/core/Random.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/gameplay/Player.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/platform/InputActionMap.h"
#include "plana/platform/InputFrame.h"
#include "plana/world/Components.h"
#include "plana/world/EntityRef.h"
#include "plana/world/GameResource.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace plana::world {
class TuningDomainRegistry;
}  // namespace plana::world

namespace plana::gameplay {

// The part of InputActionMap game code may use: register its own contexts and pick the active one. Input is read
// only through GameWorld::GetPlayerInput(); loading or saving bindings and evaluating frames stay with the
// engine.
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

// The part of PhysicsWorld game code may use: queries only (scene queries, body activity, read-only tuning). Contacts
// are CollisionMessage messages (GameWorld::ReadMessages). Commands are requests (plana/physics/PhysicsRequests.h):
// physics owns the Transform of what it moves and every body's RigidBodyRuntimeComponent velocity, so a game moves a
// body or character with TeleportRequest and changes a velocity with SetVelocityRequest; one-shots are
// BodyImpulseRequest, CharacterJumpRequest, RagdollActivateRequest. Stepping, syncing, resetting and shutting down the
// simulation, and editing tuning stores, stay with the engine (ARCHITECTURE.md 3.5).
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

    [[nodiscard]] bool IsBodyActive(world::EntityId Entity) const {
        return World->IsBodyActive(Entity);
    }

    [[nodiscard]] const physics::SurfaceMaterialTable& GetSurfaceMaterialTable() const noexcept {
        return std::as_const(*World).GetSurfaceMaterialTable();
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
template <world::DeclarableAccess... AccessTypes>
struct Reads {};
template <world::DeclarableAccess... AccessTypes>
struct Writes {};

template <typename ReadList, typename WriteList>
class GameWorld;

// What a game system body gets instead of the World: the components its Reads/Writes declare (a Reads type arrives
// const, so writing it does not compile; an undeclared type does not compile at all), entity lookups, requests to
// engine systems (World::SendRequest), messages (ReadMessages/WriteMessage), the tick's time and input and the physics
// view. Game systems run only on ticks that advance time: a paused tick (or a simulation speed of 0) skips them, so
// GetFixedTime().DeltaSec is always > 0 and no "am I paused?" check is needed.
template <typename... ReadTypes, typename... WriteTypes>
class GameWorld<Reads<ReadTypes...>, Writes<WriteTypes...>> {
    static_assert(
        (!world::OwnedComponent<WriteTypes> && ...),
        "Writes<> lists engine state one module owns (a *RuntimeComponent); read it from Reads<> and send its module "
        "a request instead (AGENTS.md rule `write-owner`)"
    );
    static_assert(
        (!world::AuthoringOnlyComponent<ReadTypes> && ...) && (!world::AuthoringOnlyComponent<WriteTypes> && ...),
        "Reads<>/Writes<> lists an authoring-only component (Tag): it only helps people and agents find entities, so "
        "game rules never depend on it; give the entities a component of the game's own instead"
    );
    static_assert(
        ((!world::NamedResource<WriteTypes> || world::GameResource<WriteTypes>) && ...),
        "Writes<> lists an engine World resource; a game writes only its own game resources "
        "(plana/world/GameResource.h, registered with World::RegisterGameResource)"
    );

public:
    template <typename ComponentType>
    static constexpr bool CanWrite = (std::is_same_v<ComponentType, WriteTypes> || ...);
    template <typename ComponentType>
    static constexpr bool CanRead = CanWrite<ComponentType> || (std::is_same_v<ComponentType, ReadTypes> || ...);
    // ComponentType& for a Writes type, const ComponentType& for a Reads type.
    template <typename ComponentType>
    using Access = std::conditional_t<CanWrite<ComponentType>, ComponentType&, const ComponentType&>;

    GameWorld(
        world::World& InTarget,
        const world::FixedTime& InTime,
        const PlayerInputs& InInput,
        const GamePhysics& InPhysics
    ) noexcept
        : Target(&InTarget)
        , TimeView(&InTime)
        , InputView(&InInput)
        , PhysicsView(&InPhysics) {}

    // The tick being simulated (the FixedTime World resource): Tick, DeltaSec (> 0), Speed.
    [[nodiscard]] const world::FixedTime& GetFixedTime() const noexcept {
        return *TimeView;
    }
    // This tick's input of one player as named actions and axes (no raw keys; ARCHITECTURE.md 3.5). List
    // PlayerComponent in Reads to find the player: the one whose Controlled is the character, or every player.
    [[nodiscard]] const platform::ResolvedInputActions& GetPlayerInput(const PlayerComponent& Player) const noexcept
        requires CanRead<PlayerComponent>
    {
        PLANA_VERIFY(Player.Slot < MaxPlayerSlots, "Player.Slot is below MaxPlayerSlots");
        return InputView->Slots[std::min(Player.Slot, MaxPlayerSlots - 1)];
    }
    [[nodiscard]] const GamePhysics& GetGamePhysics() const noexcept {
        return *PhysicsView;
    }

    // Deterministic random numbers with no carried state, so replays, rewinds and every network peer draw the same
    // values: the stream depends only on the world seed, the tick, the entity and Salt (pick a different Salt per use,
    // e.g. a hash of "spawn_offset"). Never use <random>, std::rand or the clock in game code.
    [[nodiscard]] core::RandomStream MakeTickRandom(const core::Uuid& Entity, u64 Salt = 0) const noexcept {
        return core::RandomStream::FromKeys(
            {Target->GetDeterministicSeed(), TimeView->Tick, Entity.High, Entity.Low, Salt}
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
    // Deferred structural changes (world::Commands). Game code makes entities only as prefabs:
    // GetCommands().SpawnPrefab(prefabs::Name(), Options) (names from the generated plana/games/<game>/Prefabs.h);
    // GetCommands().Despawn(Entity) despawns Entity with its children. Both apply at the next sync point
    // (World::ApplyCommands): PrePhysics game systems reach world.apply_commands before physics.
    [[nodiscard]] world::Commands& GetCommands() noexcept {
        return Target->GetCommands();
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

    // No AddOrReplace / Remove: a game changes which components an entity has only by spawning prefabs
    // (GetCommands().SpawnPrefab), whose required components are checked when the prefab loads.

    // Every entity holding all ComponentTypes, in ascending EntityId order: Function(EntityId, Access<Types>...).
    // Entities cannot be created or destroyed inside (queue them, or collect and create after the loop).
    template <typename... ComponentTypes, typename FunctionType>
        requires(sizeof...(ComponentTypes) > 0 && (CanRead<ComponentTypes> && ...))
    void Each(FunctionType&& Function) {
        Target->template Each<ComponentTypes...>([&Function](world::EntityId Entity, ComponentTypes&... Components) {
            Function(Entity, static_cast<Access<ComponentTypes>>(Components)...);
        });
    }

    // --- Resources ---
    // A World resource the system declares: its game resources (plana/world/GameResource.h; Writes<> to change one)
    // and engine resources it may read (Reads<world::ActiveCamera>). Game-wide state lives here, never in IGameModule
    // members, so Inspect, saves and rewinds see it.
    template <world::NamedResource ResourceType>
        requires CanRead<ResourceType>
    [[nodiscard]] Access<ResourceType> GetResource() const noexcept {
        auto* const Found = Target->template TryGetResource<ResourceType>();
        PLANA_VERIFY(
            Found != nullptr && (!CanWrite<ResourceType> || Target->template IsGameResource<ResourceType>()),
            "resource '{}' is not in this World: register a game resource in IGameModule::OnRegisterComponents "
            "(World::RegisterGameResource)",
            ResourceType::ResourceName
        );
        return *Found;
    }

    // --- Messages ---
    // What happened this tick (plana/world/Message.h): MessageType in Reads<> to read, in Writes<> to write. The
    // scheduler runs this system after every writer of a message it reads.
    template <world::NamedMessage MessageType>
        requires CanRead<MessageType>
    [[nodiscard]] std::span<const MessageType> ReadMessages() const {
        return std::as_const(*Target).template ReadMessages<MessageType>();
    }
    template <world::NamedMessage MessageType>
        requires CanWrite<MessageType>
    void WriteMessage(MessageType Message) {
        Target->WriteMessage(std::move(Message));
    }

    // --- Requests ---
    // A one-shot command to the engine system that takes RequestType this tick (World::SendRequest).
    template <world::ReflectableRequest RequestType>
    void SendRequest(RequestType Request) {
        Target->SendRequest(std::move(Request));
    }

private:
    world::World* Target = nullptr;
    const world::FixedTime* TimeView = nullptr;
    const PlayerInputs* InputView = nullptr;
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
    // "<module name>.<system>", e.g. "first_person_sample.fire_projectiles" (IGameModule::GetName()).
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
            [Body = std::move(Run)](
                world::World& Target,
                const world::FixedTime& Time,
                const PlayerInputs& Input,
                const GamePhysics& Physics
            ) {
                GameWorldType View(Target, Time, Input, Physics);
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
        [[nodiscard]] static world::SystemAccess ReadNames() {
            return world::Access<ReadTypes...>();
        }
        [[nodiscard]] static world::SystemAccess WriteNames() {
            return world::Access<WriteTypes...>();
        }
    };

    using ErasedRun =
        std::function<void(world::World&, const world::FixedTime&, const PlayerInputs&, const GamePhysics&)>;
    [[nodiscard]] bool AddErased(
        GameSystemDescription Description,
        const world::SystemAccess& ReadNames,
        world::SystemAccess WriteNames,
        ErasedRun Run,
        std::string& OutError
    );

    world::SystemScheduler* Systems = nullptr;
    std::string NamePrefix;  // "<project_name>." that every system name must start with.
};

// Engine systems game systems order against (After/Before), per stage, in their default order:
//   Input:         audio.update -> runtime.timeline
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

    // The game's one name, snake_case: its games/<name>/ folder and plana_project.json "name", the prefix of its
    // system names, and the value a scene's `required_game_module` holds. games/<name>/content, when it exists, is
    // mounted as 'game://'.
    [[nodiscard]] virtual std::string_view GetName() const noexcept = 0;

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

    // Game-rule state for agents and tests (subsystem_inspect "game", sim_step observe): what the module
    // knows that components alone do not say, e.g. "player is driving", score, mission step. Called only
    // on request, never per frame; the World is read-only. Default: an empty object.
    [[nodiscard]] virtual core::Json Inspect(const world::World& SourceWorld) const;

    // Called during Runtime::Shutdown before engine subsystems tear down.
    virtual void OnShutdown(GameModuleContext& Context) {
        (void)Context;
    }
};

}  // namespace plana::gameplay
