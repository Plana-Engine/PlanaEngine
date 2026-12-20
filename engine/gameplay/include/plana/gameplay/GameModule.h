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
#include "plana/physics/PhysicsTypes.h"
#include "plana/platform/InputFrame.h"
#include "plana/world/Components.h"
#include "plana/world/EntityRef.h"
#include "plana/world/GameResource.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace plana::physics {
class PhysicsWorld;
}  // namespace plana::physics

namespace plana::gameplay {

// Read-only physics queries for game code: the one engine service a game system may list in Reads<>.
// Holds the physics world as const, so game code can ask but never step, reset or change bodies.
class GamePhysics {
public:
    static constexpr std::string_view ServiceName = "GamePhysics";

    GamePhysics() = default;
    explicit GamePhysics(const physics::PhysicsWorld& InWorld) noexcept
        : World(&InWorld) {}

    [[nodiscard]] bool IsValid() const noexcept {
        return World != nullptr;
    }

    [[nodiscard]] u32 LayerBit(core::StringId Layer) const;
    [[nodiscard]] u32 LayerMask(std::initializer_list<core::StringId> Layers) const;
    [[nodiscard]] u32 LayerMask(std::span<const core::StringId> Layers) const;

    [[nodiscard]] physics::RaycastHit RaycastClosest(const physics::RaycastQuery& Query) const;
    [[nodiscard]] std::vector<physics::RaycastHit> RaycastAll(const physics::RaycastQuery& Query) const;
    [[nodiscard]] physics::SweepHit SweepSphereClosest(const physics::SphereSweepQuery& Query) const;
    [[nodiscard]] std::vector<physics::SweepHit> SweepSphereAll(const physics::SphereSweepQuery& Query) const;
    [[nodiscard]] physics::SweepHit SweepCapsuleClosest(const physics::CapsuleSweepQuery& Query) const;
    [[nodiscard]] std::vector<physics::SweepHit> SweepCapsuleAll(const physics::CapsuleSweepQuery& Query) const;
    [[nodiscard]] std::vector<physics::OverlapHit> OverlapSphere(const physics::SphereOverlapQuery& Query) const;
    [[nodiscard]] std::vector<physics::OverlapHit> OverlapBox(const physics::BoxOverlapQuery& Query) const;
    [[nodiscard]] std::vector<physics::OverlapHit> OverlapCapsule(const physics::CapsuleOverlapQuery& Query) const;

    [[nodiscard]] bool IsBodyActive(world::EntityId Entity) const;

private:
    const physics::PhysicsWorld* World = nullptr;
};

template <typename AccessType>
concept GameService = std::same_as<AccessType, GamePhysics>;

template <typename ReadList, typename WriteList, typename SendList>
struct CheckedGameWorld;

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

template <typename ReadList, typename WriteList, typename SendList = world::Sends<>>
using GameWorld = typename CheckedGameWorld<ReadList, WriteList, SendList>::Type;

template <typename ViewType>
inline constexpr bool IsGameWorld = false;
template <typename ReadList, typename WriteList, typename SendList>
inline constexpr bool IsGameWorld<world::SystemWorld<ReadList, WriteList, SendList, world::Takes<>>> =
    std::is_same_v<GameWorld<ReadList, WriteList, SendList>, world::SystemWorld<ReadList, WriteList, SendList>>;

struct EventSystemPlacement {
    std::string Name{};
    std::vector<std::string> After{};
    std::vector<std::string> Before{};
};

// Adds a game module's systems. A failed Add keeps its error and every later Add does nothing; the runtime reports
// Status() once OnRegisterSystems returns, so registration code is a plain list of Add calls.
class GameSystemRegistrar {
public:
    GameSystemRegistrar(
        world::SystemScheduler& InSystems,
        std::string InNamePrefix,
        const GameStateResource* InStates = nullptr
    );

    template <typename GameWorldType>
    void Add(world::SystemPlacement Placement, void (*Run)(GameWorldType&)) {
        AddChecked<GameWorldType>(std::move(Placement), RunCondition{}, Run);
    }

    template <typename GameWorldType, typename StateEnum>
        requires std::is_enum_v<StateEnum>
    void AddInState(StateEnum State, world::SystemPlacement Placement, void (*Run)(GameWorldType&)) {
        AddChecked<GameWorldType>(
            std::move(Placement),
            RunCondition{.When = RunWhen::InState, .State = GameStateName(State)},
            Run
        );
    }

    template <typename GameWorldType, typename StateEnum>
        requires std::is_enum_v<StateEnum>
    void AddOnEnter(StateEnum State, EventSystemPlacement Placement, void (*Run)(GameWorldType&)) {
        AddChecked<GameWorldType>(
            ToStateTransition(std::move(Placement), RunWhen::OnEnter),
            RunCondition{.When = RunWhen::OnEnter, .State = GameStateName(State)},
            Run
        );
    }

    template <typename GameWorldType, typename StateEnum>
        requires std::is_enum_v<StateEnum>
    void AddOnExit(StateEnum State, EventSystemPlacement Placement, void (*Run)(GameWorldType&)) {
        AddChecked<GameWorldType>(
            ToStateTransition(std::move(Placement), RunWhen::OnExit),
            RunCondition{.When = RunWhen::OnExit, .State = GameStateName(State)},
            Run
        );
    }

    template <typename GameWorldType>
    void AddOnPlayerJoined(EventSystemPlacement Placement, void (*Run)(GameWorldType&, PlayerComponent&)) {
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
            FailNoRun(Placement.Name);
            return;
        }
        Keep(AddErased(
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
        ));
    }

    // Success, or the error of the first Add that failed.
    [[nodiscard]] const core::Result<void>& Status() const noexcept {
        return Outcome;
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

        [[nodiscard]] bool IsStateHook() const noexcept {
            return When == RunWhen::OnEnter || When == RunWhen::OnExit;
        }
        // Runs only while the game is in State (or on entering or leaving it).
        [[nodiscard]] bool InGameState() const noexcept {
            return When == RunWhen::InState || IsStateHook();
        }
    };

    template <typename GameWorldType>
    void AddChecked(world::SystemPlacement Placement, RunCondition Condition, void (*Run)(GameWorldType&)) {
        static_assert(
            IsGameWorld<GameWorldType>,
            "a game system's view is a gameplay::GameWorld<world::Reads<...>, world::Writes<...>>"
        );
        if (!Run) {
            FailNoRun(Placement.Name);
            return;
        }
        Keep(AddErased(
            std::move(Placement),
            std::move(Condition),
            GameWorldType::ReadAccess(),
            GameWorldType::WriteAccess(),
            GameWorldType::SendAccess(),
            [Run](world::World& Target) {
                GameWorldType View(Target);
                Run(View);
            }
        ));
    }

    [[nodiscard]] static world::SystemPlacement ToStateTransition(EventSystemPlacement Placement, RunWhen When);
    [[nodiscard]] static world::SystemPlacement ToPlayerJoined(EventSystemPlacement Placement);
    static void ForEachJoinedPlayer(world::World& Target, const std::function<void(PlayerComponent&)>& Function);
    void FailNoRun(const std::string& SystemName);
    void Keep(core::Result<void> Added);

    // Fails when Placement breaks a rule for game systems: name prefix, fixed-tick stage, state hooks, known state.
    [[nodiscard]] core::Result<void> CheckPlacement(
        const world::SystemPlacement& Placement,
        const RunCondition& Condition
    ) const;

    using ErasedRun = std::function<void(world::World&)>;
    // Does nothing once an earlier Add failed.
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
    core::Result<void> Outcome;
};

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
    template <world::GameMessage MessageType>
    void RegisterGameMessage() {
        Target.RegisterMessage<MessageType>();
    }
    template <world::TuningResource TuningType>
    void RegisterTuning() {
        Target.RegisterGameTuning<TuningType>();
    }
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

class IGameModule {
public:
    virtual ~IGameModule() = default;

    [[nodiscard]] virtual std::string_view GetName() const noexcept = 0;

    virtual void OnRegisterComponents(GameComponentRegistrar& Components) {
        (void)Components;
    }

    virtual void OnRegisterSystems(GameSystemRegistrar& Systems) {
        (void)Systems;
    }
};

}  // namespace plana::gameplay
