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
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/Random.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/gameplay/GameState.h"
#include "plana/gameplay/Player.h"
#include "plana/gameplay/PlayerSpawn.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/platform/InputActionMap.h"
#include "plana/platform/InputFrame.h"
#include "plana/world/Components.h"
#include "plana/world/EntityRef.h"
#include "plana/world/GameResource.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace plana::world {
class TuningDomainRegistry;
}  // namespace plana::world

namespace plana::gameplay {

// The part of InputActionMap game code may use: register its own contexts and pick the active one (in
// IGameModule::OnInitialize; loading a scene keeps it). Input is read only through the PlayerInputs resource
// (PlayerInputs::ForPlayer); loading or saving bindings and evaluating frames stay with the engine.
class GameInputContexts {
public:
    GameInputContexts() = default;
    explicit GameInputContexts(platform::InputActionMap& InMap) noexcept
        : Map(&InMap) {}

    void RegisterContext(core::StringId Name, platform::InputContextBindings Bindings);
    [[nodiscard]] bool HasContext(core::StringId Name) const;
    void SetActiveContext(core::StringId Name);
    // The empty id without an input map.
    [[nodiscard]] core::StringId GetActiveContext() const;

private:
    platform::InputActionMap* Map = nullptr;
};

// The part of PhysicsWorld game code may use: queries only (scene queries, body activity, read-only tuning). Contacts
// are CollisionMessage messages (ReadMessages on the system's view). Commands are requests
// (plana/physics/PhysicsRequests.h): physics owns the Transform of what it moves and every body's
// RigidBodyRuntimeComponent velocity, so a game moves a body or character with TeleportRequest and changes a velocity
// with SetVelocityRequest; one-shots are BodyImpulseRequest, CharacterJumpRequest, RagdollActivateRequest. Stepping,
// syncing, resetting and shutting down the simulation, and editing tuning stores, stay with the engine
// (ARCHITECTURE.md 3.5).
class GamePhysics {
public:
    // An engine service game systems declare in Reads<> (GetResource<GamePhysics>()).
    static constexpr std::string_view ServiceName = "GamePhysics";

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

// Non-owning engine service view exposed to IGameModule outside its systems (initialize, shutdown)
// without creating a reverse dependency on plana::runtime (respects VerifyModuleDag.cmake). It carries no World:
// game systems reach components only through their GameWorld, and Inspect reads a const World.
// No file system access: game state lives in components and Tuning, never in files the game writes itself.
struct GameModuleContext {
    GamePhysics Physics{};
    GameInputContexts InputContexts{};
    world::TuningDomainRegistry* TuningRegistry = nullptr;
};

// Engine services (plana/world/EngineService.h) a game system may declare: GamePhysics only. The others (PhysicsWorld,
// AudioEngine) also step, sync or reset what they run, which stays with the engine.
template <typename AccessType>
concept GameService = std::same_as<AccessType, GamePhysics>;

template <typename ReadList, typename WriteList, typename SendList>
struct CheckedGameWorld;

// The game's rules on a view, checked when GameWorld names it.
template <typename... ReadTypes, typename... WriteTypes, typename... SendTypes>
struct CheckedGameWorld<world::Reads<ReadTypes...>, world::Writes<WriteTypes...>, world::Sends<SendTypes...>> {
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
        "(plana/world/GameResource.h, registered with GameComponentRegistrar::RegisterGameResource)"
    );
    static_assert(
        ((!world::EngineService<ReadTypes> || GameService<ReadTypes>) && ...) &&
            (!world::EngineService<WriteTypes> && ...),
        "Reads<>/Writes<> lists an engine service; a game reads only gameplay::GamePhysics (in Reads<>)"
    );

    using Type =
        world::SystemWorld<world::Reads<ReadTypes...>, world::Writes<WriteTypes...>, world::Sends<SendTypes...>>;
};

// What a game system body gets instead of the World: the engine's one system view (world::SystemWorld) with the
// game's rules checked at compile time. Its Writes<> holds no engine state (a *RuntimeComponent), authoring-only
// component, engine resource or engine service; it takes no requests. The tick's time is the world::FixedTime resource,
// input the PlayerInputs resource and scene queries the GamePhysics service, each declared in Reads<> like every other
// thing the system touches. Game systems run only on ticks that advance time: a paused tick (or a simulation speed of
// 0) skips them, so FixedTime::DeltaSec is always > 0 and no "am I paused?" check is needed.
template <typename ReadList, typename WriteList, typename SendList = world::Sends<>>
using GameWorld = typename CheckedGameWorld<ReadList, WriteList, SendList>::Type;

// True for a view GameWorld made (its rules hold); false for other views, such as one that takes requests.
template <typename ViewType>
inline constexpr bool IsGameWorld = false;
template <typename ReadList, typename WriteList, typename SendList>
inline constexpr bool IsGameWorld<world::SystemWorld<ReadList, WriteList, SendList, world::Takes<>>> =
    std::is_same_v<GameWorld<ReadList, WriteList, SendList>, world::SystemWorld<ReadList, WriteList, SendList>>;

// Name and order of a system that runs once on an event: the game entering or leaving a state
// (GameSystemRegistrar::AddOnEnter / AddOnExit, always in the StateTransition stage) or a player joining
// (AddOnPlayerJoined, always at the start of the Input stage). After/Before order it among the other systems there.
struct EventSystemPlacement {
    std::string Name{};
    std::vector<std::string> After{};
    std::vector<std::string> Before{};
};

// What IGameModule::OnRegisterSystems gets instead of the SystemScheduler: it can only add systems, only in
// fixed-tick stages and only under the module's own name prefix. Engine systems cannot be removed, disabled or
// replaced from game code. A body runs only on ticks that advance time, with the World of that tick:
//   using GoalWorld = GameWorld<world::Reads<CourseGoalComponent>, world::Writes<CourseRunnerComponent>>;
//   void RecordFinishedRunners(GoalWorld& World);
//   return Systems.Add<GoalWorld>({.Name = "my_game.record", .Stage = world::SystemStage::PostPhysics},
//       RecordFinishedRunners);
// A game with a game state (plana/gameplay/GameState.h) runs a system only in one state (AddInState) or once when
// the game enters or leaves a state (AddOnEnter / AddOnExit, in the StateTransition stage). A system added with
// AddOnPlayerJoined runs once for each player that joined (plana/gameplay/PlayerSpawn.h), before the game's other
// Input systems. These event systems run on paused ticks too, so a state an agent changes or a scene it loads while
// paused is entered fully.
class GameSystemRegistrar {
public:
    // States is the game's GameStateResource, or nullptr for a game without one.
    GameSystemRegistrar(
        world::SystemScheduler& InSystems,
        std::string InNamePrefix,
        const GameStateResource* InStates = nullptr
    );

    template <typename GameWorldType>
    [[nodiscard]] core::Result<void> Add(world::SystemPlacement Placement, std::function<void(GameWorldType&)> Run) {
        return AddChecked<GameWorldType>(std::move(Placement), RunCondition{}, std::move(Run));
    }

    // Runs the system only on ticks the game spends in State.
    template <typename GameWorldType, typename StateEnum>
        requires std::is_enum_v<StateEnum>
    [[nodiscard]] core::Result<void> AddInState(
        StateEnum State,
        world::SystemPlacement Placement,
        std::function<void(GameWorldType&)> Run
    ) {
        return AddChecked<GameWorldType>(
            std::move(Placement),
            RunCondition{.When = RunWhen::InState, .State = GameStateName(State)},
            std::move(Run)
        );
    }

    // Runs the system once, on the tick the game enters State (the first tick enters the initial state).
    template <typename GameWorldType, typename StateEnum>
        requires std::is_enum_v<StateEnum>
    [[nodiscard]] core::Result<void> AddOnEnter(
        StateEnum State,
        EventSystemPlacement Placement,
        std::function<void(GameWorldType&)> Run
    ) {
        return AddChecked<GameWorldType>(
            ToStateTransition(std::move(Placement), RunWhen::OnEnter),
            RunCondition{.When = RunWhen::OnEnter, .State = GameStateName(State)},
            std::move(Run)
        );
    }

    // Runs the system once, on the tick the game leaves State, before the state's DespawnOnExit entities go.
    template <typename GameWorldType, typename StateEnum>
        requires std::is_enum_v<StateEnum>
    [[nodiscard]] core::Result<void> AddOnExit(
        StateEnum State,
        EventSystemPlacement Placement,
        std::function<void(GameWorldType&)> Run
    ) {
        return AddChecked<GameWorldType>(
            ToStateTransition(std::move(Placement), RunWhen::OnExit),
            RunCondition{.When = RunWhen::OnExit, .State = GameStateName(State)},
            std::move(Run)
        );
    }

    // Runs the system once for each player that joined (JoinedPlayers), at the start of the next tick's Input stage,
    // with that player's PlayerComponent, which controls nothing yet: the place to give it a character
    // (FindPlayerStart, Commands::SpawnPrefab, then Controlled; plana/gameplay/PlayerSpawn.h).
    template <typename GameWorldType>
    [[nodiscard]] core::Result<void> AddOnPlayerJoined(
        EventSystemPlacement Placement,
        std::function<void(GameWorldType&, PlayerComponent&)> Run
    ) {
        static_assert(
            IsGameWorld<GameWorldType>,
            "a game system's view is a gameplay::GameWorld<world::Reads<...>, world::Writes<...>>"
        );
        static_assert(
            GameWorldType::template CanWrite<PlayerComponent>,
            "an AddOnPlayerJoined system gets the joined player to change: list gameplay::PlayerComponent in its "
            "Writes<>"
        );
        if (!Run) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("game system '{}' has no Run function", Placement.Name)
            );
        }
        return AddErased(
            ToPlayerJoined(std::move(Placement)),
            RunCondition{.When = RunWhen::OnPlayerJoined},
            GameWorldType::ReadAccess().With(world::SystemAccess::Of<JoinedPlayers>()),
            GameWorldType::WriteAccess(),
            GameWorldType::SendAccess(),
            [Body = std::move(Run)](world::World& Target) {
                GameWorldType View(Target);
                ForEachJoinedPlayer(Target, [&](PlayerComponent& Player) {
                    Body(View, Player);
                });
            }
        );
    }

private:
    enum class RunWhen : u8 {
        Always,
        InState,
        OnEnter,
        OnExit,
        OnPlayerJoined,
    };
    struct RunCondition {
        RunWhen When = RunWhen::Always;
        core::StringId State{};
    };

    template <typename GameWorldType>
    [[nodiscard]] core::Result<void> AddChecked(
        world::SystemPlacement Placement,
        RunCondition Condition,
        std::function<void(GameWorldType&)> Run
    ) {
        static_assert(
            IsGameWorld<GameWorldType>,
            "a game system's view is a gameplay::GameWorld<world::Reads<...>, world::Writes<...>>"
        );
        if (!Run) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("game system '{}' has no Run function", Placement.Name)
            );
        }
        return AddErased(
            std::move(Placement),
            std::move(Condition),
            GameWorldType::ReadAccess(),
            GameWorldType::WriteAccess(),
            GameWorldType::SendAccess(),
            [Body = std::move(Run)](world::World& Target) {
                GameWorldType View(Target);
                Body(View);
            }
        );
    }

    [[nodiscard]] static world::SystemPlacement ToStateTransition(EventSystemPlacement Placement, RunWhen When);
    [[nodiscard]] static world::SystemPlacement ToPlayerJoined(EventSystemPlacement Placement);
    // Calls Function with the PlayerComponent of every player in JoinedPlayers, in join order.
    static void ForEachJoinedPlayer(world::World& Target, const std::function<void(PlayerComponent&)>& Function);

    using ErasedRun = std::function<void(world::World&)>;
    [[nodiscard]] core::Result<void> AddErased(
        world::SystemPlacement Placement,
        RunCondition Condition,
        const world::SystemAccess& ReadNames,
        world::SystemAccess WriteNames,
        world::SystemAccess SendNames,
        ErasedRun Run
    );

    world::SystemScheduler* Systems = nullptr;
    std::string NamePrefix;  // "<project_name>." that every system name must start with.
    const GameStateResource* States = nullptr;
};

// What IGameModule::OnRegisterComponents may do to the World: register the game's components and game resources,
// and its game state. The game reaches the World's entities and resources only from its systems, through
// gameplay::GameWorld.
class GameComponentRegistrar final {
public:
    explicit GameComponentRegistrar(world::World& InTarget) noexcept
        : Target(InTarget) {}

    template <world::ReflectableComponent ComponentType>
    void RegisterComponent() {
        (void)Target.RegisterComponent<ComponentType>();
    }
    template <world::GameResource ResourceType>
    void RegisterGameResource() {
        Target.RegisterGameResource<ResourceType>();
    }
    // The game's flow states (plana/gameplay/GameState.h): every value of StateEnum, the first tick entering Initial.
    // A game has one state enum; registering a second is a bug.
    template <typename StateEnum>
        requires std::is_enum_v<StateEnum>
    void RegisterGameState(StateEnum Initial) {
        std::vector<core::StringId> Names;
        Names.reserve(core::EnumValues<StateEnum>.size());
        for (const StateEnum Value : core::EnumValues<StateEnum>) {
            Names.push_back(GameStateName(Value));
        }
        const core::Result<void> Set = SetGameStates(Target, std::move(Names), GameStateName(Initial));
        PLANA_VERIFY(Set.has_value(), "RegisterGameState: {}", Set.has_value() ? "" : Set.error().Message);
    }

private:
    world::World& Target;
};
// Engine systems run in the runtime's stage table (subsystem_inspect "systems", engine_order). A game system orders
// against them by name (After/Before); without constraints it runs after the stage's engine systems.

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
    virtual void OnRegisterComponents(GameComponentRegistrar& Components) {
        (void)Components;
    }

    // Called once after core engine subsystems and TuningDomainRegistry are initialized.
    [[nodiscard]] virtual bool OnInitialize(GameModuleContext& Context) {
        (void)Context;
        return true;
    }

    // Called once during Runtime::Initialize, after the engine systems are registered, to add the
    // module's systems (GameSystemRegistrar::Add). An error or an invalid schedule (unknown After/Before
    // names, cycles) fails Initialize.
    [[nodiscard]] virtual core::Result<void> OnRegisterSystems(GameSystemRegistrar& Systems) {
        (void)Systems;
        return {};
    }

    // Game-rule state for agents and tests (subsystem_inspect "game", sim_step observe): what the module
    // knows that components alone do not say, e.g. "player is sitting", score, mission step. Called only
    // on request, never per frame; the World is read-only. Default: an empty object.
    [[nodiscard]] virtual core::Json Inspect(const world::World& SourceWorld) const;

    // Called during Runtime::Shutdown before engine subsystems tear down.
    virtual void OnShutdown(GameModuleContext& Context) {
        (void)Context;
    }
};

}  // namespace plana::gameplay
