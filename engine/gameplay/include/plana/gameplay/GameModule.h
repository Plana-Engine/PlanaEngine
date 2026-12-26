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
#include "plana/gameplay/UiScreen.h"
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

// A pause is a state of its own: a system that runs in one is added with AddInState(<the pause>).
struct GameSystemPlacement {
    std::string Name{};
    world::RequiredStage<world::SystemStage> Stage;
    std::vector<std::string> After{};
    std::vector<std::string> Before{};
    world::RunsOn Machines = world::RunsOn::EveryMachine;
};

struct EventSystemPlacement {
    std::string Name{};
    std::vector<std::string> After{};
    std::vector<std::string> Before{};
    world::RunsOn Machines = world::RunsOn::EveryMachine;
};

class GameSystemRegistrar {
public:
    GameSystemRegistrar(
        world::SystemScheduler& InSystems,
        std::string InNamePrefix,
        const GameStateResource* InStates = nullptr
    );

    template <typename GameWorldType>
    void Add(GameSystemPlacement Placement, void (*Run)(GameWorldType&)) {
        AddChecked<GameWorldType>(std::move(Placement), RunCondition{}, Run);
    }

    template <typename GameWorldType, typename StateEnum>
        requires std::is_enum_v<StateEnum>
    void AddInState(StateEnum State, GameSystemPlacement Placement, void (*Run)(GameWorldType&)) {
        AddChecked<GameWorldType>(
            std::move(Placement),
            RunCondition{.When = RunWhen::InState, .State = GameStateName(State)},
            Run
        );
    }

    template <typename GameWorldType, typename StateEnum>
        requires std::is_enum_v<StateEnum>
    void AddOnEnter(StateEnum State, EventSystemPlacement Placement, void (*Run)(GameWorldType&)) {
        CheckLeavesScreensToTheState<GameWorldType>();
        const RunCondition Condition{.When = RunWhen::OnEnter, .State = GameStateName(State)};
        AddChecked<GameWorldType>(ToStateTransition(std::move(Placement), Condition), Condition, Run);
    }

    template <typename GameWorldType, typename StateEnum>
        requires std::is_enum_v<StateEnum>
    void AddOnExit(StateEnum State, EventSystemPlacement Placement, void (*Run)(GameWorldType&)) {
        CheckLeavesScreensToTheState<GameWorldType>();
        const RunCondition Condition{.When = RunWhen::OnExit, .State = GameStateName(State)};
        AddChecked<GameWorldType>(ToStateTransition(std::move(Placement), Condition), Condition, Run);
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
        AddErased(
            ToPlayerJoined(std::move(Placement)),
            RunCondition{.When = RunWhen::OnPlayerJoined},
            GameWorldType::ReadAccess().With(world::SystemAccess::Of<PlayerRuntimeComponent>()),
            GameWorldType::WriteAccess(),
            GameWorldType::SendAccess(),
            [Run](world::World& Target) {
                GameWorldType View(Target);
                ForEachJoiningPlayer(Target, [&](PlayerComponent& Player) {
                    Run(View, Player);
                });
            }
        );
    }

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
        [[nodiscard]] bool InGameState() const noexcept {
            return When == RunWhen::InState || IsStateHook();
        }
        [[nodiscard]] bool Holds(const GameStateResource& Current) const noexcept;
    };

    template <typename GameWorldType>
    static consteval void CheckLeavesScreensToTheState() {
        static_assert(
            !GameWorldType::template CanSend<OpenScreenRequest>,
            "an AddOnEnter/AddOnExit system opens a UI screen; give the state its screen with "
            "GameComponentRegistrar::RegisterStateScreen and the engine opens and closes it"
        );
        static_assert(
            !GameWorldType::template CanSend<CloseScreenRequest>,
            "an AddOnEnter/AddOnExit system closes a UI screen; give the state its screen with "
            "GameComponentRegistrar::RegisterStateScreen and the engine opens and closes it"
        );
    }

    template <typename GameWorldType>
    void AddChecked(GameSystemPlacement Placement, RunCondition Condition, void (*Run)(GameWorldType&)) {
        static_assert(
            IsGameWorld<GameWorldType>,
            "a game system's view is a gameplay::GameWorld<world::Reads<...>, world::Writes<...>>"
        );
        if (!Run) {
            FailNoRun(Placement.Name);
            return;
        }
        AddErased(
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

    [[nodiscard]] GameSystemPlacement ToStateTransition(
        EventSystemPlacement Placement,
        const RunCondition& Condition
    ) const;
    [[nodiscard]] static GameSystemPlacement ToPlayerJoined(EventSystemPlacement Placement);
    static void ForEachJoiningPlayer(world::World& Target, const std::function<void(PlayerComponent&)>& Function);
    void FailNoRun(const std::string& SystemName);

    [[nodiscard]] core::Result<void> CheckPlacement(
        const GameSystemPlacement& Placement,
        const RunCondition& Condition
    ) const;

    using ErasedRun = std::function<void(world::World&)>;
    // Keeps the first failure in Outcome; nothing is added after it.
    void AddErased(
        GameSystemPlacement Placement,
        RunCondition Condition,
        const world::SystemAccess& ReadNames,
        world::SystemAccess WriteNames,
        world::SystemAccess SendNames,
        ErasedRun Run
    );

    world::SystemScheduler* Systems = nullptr;
    std::string NamePrefix;
    const GameStateResource* States = nullptr;
    core::Result<void> Outcome;
};

class GameComponentRegistrar final {
public:
    explicit GameComponentRegistrar(world::World& InTarget) noexcept
        : Target(InTarget) {}

    template <world::ReflectableComponent ComponentType>
    void RegisterComponent() {
        Target.RegisterComponent<ComponentType>();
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
    template <typename StateEnum>
        requires std::is_enum_v<StateEnum>
    void RegisterGameState(StateEnum Initial) {
        const core::Result<void> Set = SetGameStates(Target, NamesOf<StateEnum>(), GameStateName(Initial));
        PLANA_VERIFY(Set.has_value(), "RegisterGameState: {}", Set.has_value() ? "" : Set.error().Message);
    }
    // The game's pauses (menu, settings), an enum of their own: enter one with PauseGame, leave with ResumeGame. While
    // one is on, only the systems added for it with AddInState run. Call after RegisterGameState.
    template <typename PauseEnum>
        requires std::is_enum_v<PauseEnum>
    void RegisterPauseState() {
        const core::Result<void> Set = SetPauseStates(Target, NamesOf<PauseEnum>());
        PLANA_VERIFY(Set.has_value(), "RegisterPauseState: {}", Set.has_value() ? "" : Set.error().Message);
    }  // Screen is open while the game is in State, a game state or a pause. Call after its enum is registered.
    template <typename StateEnum>
        requires std::is_enum_v<StateEnum>
    void RegisterStateScreen(StateEnum State, core::UiScreenPath Screen) {
        const core::Result<void> Set = SetStateScreen(Target, GameStateName(State), std::move(Screen));
        PLANA_VERIFY(Set.has_value(), "RegisterStateScreen: {}", Set.has_value() ? "" : Set.error().Message);
    }

private:
    template <typename StateEnum>
    [[nodiscard]] static std::vector<core::StringId> NamesOf() {
        std::vector<core::StringId> Names;
        Names.reserve(core::EnumValues<StateEnum>.size());
        for (const StateEnum Value : core::EnumValues<StateEnum>) {
            Names.push_back(GameStateName(Value));
        }
        return Names;
    }

    world::World& Target;
};

class IGameModule {
public:
    virtual ~IGameModule() = default;

    [[nodiscard]] virtual std::string_view GetName() const noexcept = 0;

    virtual void OnRegisterComponents(GameComponentRegistrar&) {}

    virtual void OnRegisterSystems(GameSystemRegistrar&) {}
};

}  // namespace plana::gameplay
