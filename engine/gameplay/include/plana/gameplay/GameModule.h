#pragma once

#include <algorithm>
#include <format>
#include <functional>
#include <initializer_list>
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
#include "plana/gameplay/UiAction.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/platform/InputFrame.h"
#include "plana/world/Components.h"
#include "plana/world/EntityRef.h"
#include "plana/world/GameResource.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace plana::gameplay {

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

private:
    physics::PhysicsWorld* World = nullptr;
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
        ((!world::ReflectableMessage<WriteTypes> || world::GameMessage<WriteTypes>) && ...),
        "Writes<> lists an engine message; its module alone writes it and games read it from Reads<>. A game writes "
        "only its own messages (IsMessage = world::GameMessageTag, plana/world/Message.h)"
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
// component, engine resource, engine service or engine message; it takes no requests. The tick's time is the
// world::FixedTime resource, input the PlayerInputs resource and scene queries the GamePhysics service, each declared
// in Reads<> like every other thing the system touches. Game systems run only on ticks that advance time: a paused tick
// (or a simulation speed of 0) skips them, so FixedTime::DeltaSec is > 0 and no "am I paused?" check is needed. The one
// exception is a state that pauses the game: its own systems run with a DeltaSec of 0 (GameSystemRegistrar).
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
//   return Systems.Add({.Name = "my_game.record", .Stage = world::SystemStage::PostPhysics},
//       RecordFinishedRunners);
// The view type comes from the body's parameter, so it is not written at the call. A body is a function pointer, so a
// capturing lambda does not compile: a system keeps no state of its own or of the module, and what a later tick reads
// back lives in a component or a game resource.
// A game with a game state (plana/gameplay/GameState.h) runs a system only in one state (AddInState) or once when
// the game enters or leaves a state (AddOnEnter / AddOnExit, in the StateTransition stage). A system added with
// AddOnPlayerJoined runs once for each player that joined (plana/gameplay/PlayerSpawn.h), before the game's other
// Input systems.
// A paused tick runs no game logic: while DevTools or an agent holds the game, players do not join and the state does
// not change; both wait for the next tick that moves. While a paused state pauses the game, only what belongs to it
// runs, with no time passing: its AddInState systems (a pause menu that reads Esc) and the systems for leaving it.
class GameSystemRegistrar {
public:
    // States is the game's GameStateResource, or nullptr for a game without one.
    GameSystemRegistrar(
        world::SystemScheduler& InSystems,
        std::string InNamePrefix,
        const GameStateResource* InStates = nullptr
    );

    template <typename GameWorldType>
    [[nodiscard]] core::Result<void> Add(world::SystemPlacement Placement, void (*Run)(GameWorldType&)) {
        return AddChecked<GameWorldType>(std::move(Placement), RunCondition{}, Run);
    }

    // Runs the system only on ticks the game spends in State.
    template <typename GameWorldType, typename StateEnum>
        requires std::is_enum_v<StateEnum>
    [[nodiscard]] core::Result<void> AddInState(
        StateEnum State,
        world::SystemPlacement Placement,
        void (*Run)(GameWorldType&)
    ) {
        return AddChecked<GameWorldType>(
            std::move(Placement),
            RunCondition{.When = RunWhen::InState, .State = GameStateName(State)},
            Run
        );
    }

    // Runs the system once, on the tick the game enters State (the first tick enters the initial state).
    template <typename GameWorldType, typename StateEnum>
        requires std::is_enum_v<StateEnum>
    [[nodiscard]] core::Result<void> AddOnEnter(
        StateEnum State,
        EventSystemPlacement Placement,
        void (*Run)(GameWorldType&)
    ) {
        return AddChecked<GameWorldType>(
            ToStateTransition(std::move(Placement), RunWhen::OnEnter),
            RunCondition{.When = RunWhen::OnEnter, .State = GameStateName(State)},
            Run
        );
    }

    // Runs the system once, on the tick the game leaves State, before the state's DespawnOnExit entities go.
    template <typename GameWorldType, typename StateEnum>
        requires std::is_enum_v<StateEnum>
    [[nodiscard]] core::Result<void> AddOnExit(
        StateEnum State,
        EventSystemPlacement Placement,
        void (*Run)(GameWorldType&)
    ) {
        return AddChecked<GameWorldType>(
            ToStateTransition(std::move(Placement), RunWhen::OnExit),
            RunCondition{.When = RunWhen::OnExit, .State = GameStateName(State)},
            Run
        );
    }

    // Runs the system once for each player that joined (JoinedPlayers), at the start of the next moving tick's Input
    // stage, with that player's PlayerComponent, which controls nothing yet: the place to give it a character
    // (FindPlayerStart, Commands::SpawnPrefab, then Controlled; plana/gameplay/PlayerSpawn.h).
    template <typename GameWorldType>
    [[nodiscard]] core::Result<void> AddOnPlayerJoined(
        EventSystemPlacement Placement,
        void (*Run)(GameWorldType&, PlayerComponent&)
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
            [Run](world::World& Target) {
                GameWorldType View(Target);
                ForEachJoinedPlayer(Target, [&](PlayerComponent& Player) {
                    Run(View, Player);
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
        void (*Run)(GameWorldType&)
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
            [Run](world::World& Target) {
                GameWorldType View(Target);
                Run(View);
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

// What IGameModule::OnRegisterComponents may do to the World: register the game's components, game resources and
// game messages, and its game state. The game reaches the World's entities and resources only from its systems, through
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
    // What happens in the game for any number of its systems to read (plana/world/Message.h): a key picked up, the
    // player caught. Systems write it with Writes<T> and read it with Reads<T>; agents read it by name.
    template <world::GameMessage MessageType>
    void RegisterGameMessage() {
        Target.RegisterMessage<MessageType>();
    }
    // Values the whole game shares (plana/world/TuningResource.h): game systems read them with Reads<T>; they change
    // only through the tuning domain of the same name, loaded from game://config/<TuningName>.json.
    template <world::TuningResource TuningType>
    void RegisterTuning() {
        Target.RegisterGameTuning<TuningType>();
    }
    // A UI action the game handles (plana/gameplay/UiAction.h), such as "memo.close": a UI button asks for it with
    // UiAction and a game system reads it as a UiActionMessage. A screen naming an action the game did not register
    // does not load.
    void RegisterUiAction(std::string_view Name) {
        const core::Result<void> Added = AddUiActionName(Target, Name);
        PLANA_VERIFY(Added.has_value(), "RegisterUiAction: {}", Added.has_value() ? "" : Added.error().Message);
    }
    // The game's flow states (plana/gameplay/GameState.h): every value of StateEnum, the first tick entering Initial.
    // The game is paused while it is in one of PausedStates (an Esc menu). A game has one state enum; registering a
    // second is a bug.
    template <typename StateEnum>
        requires std::is_enum_v<StateEnum>
    void RegisterGameState(StateEnum Initial, std::initializer_list<StateEnum> PausedStates = {}) {
        std::vector<core::StringId> Names;
        Names.reserve(core::EnumValues<StateEnum>.size());
        for (const StateEnum Value : core::EnumValues<StateEnum>) {
            Names.push_back(GameStateName(Value));
        }
        std::vector<core::StringId> PausedNames;
        for (const StateEnum Paused : PausedStates) {
            PausedNames.push_back(GameStateName(Paused));
        }
        const core::Result<void> Set =
            SetGameStates(Target, std::move(Names), GameStateName(Initial), std::move(PausedNames));
        PLANA_VERIFY(Set.has_value(), "RegisterGameState: {}", Set.has_value() ? "" : Set.error().Message);
    }

private:
    world::World& Target;
};
// Engine systems run in the runtime's stage table (engine_state "systems", engine_order). A game system orders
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

    // Called during Runtime::Initialize before the tuning files load and the initial scene is read.
    virtual void OnRegisterComponents(GameComponentRegistrar& Components) {
        (void)Components;
    }

    // Called once during Runtime::Initialize, after the engine systems are registered, to add the
    // module's systems (GameSystemRegistrar::Add). An error or an invalid schedule (unknown After/Before
    // names, cycles) fails Initialize.
    [[nodiscard]] virtual core::Result<void> OnRegisterSystems(GameSystemRegistrar& Systems) {
        (void)Systems;
        return {};
    }
};

}  // namespace plana::gameplay
