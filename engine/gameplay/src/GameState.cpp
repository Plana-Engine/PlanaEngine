#include "plana/gameplay/GameState.h"

#include <algorithm>
#include <format>
#include <set>
#include <utility>
#include <vector>

#include "plana/core/Log.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/World.h"

namespace plana::gameplay {

bool GameStateResource::Has(core::StringId State) const {
    return std::ranges::contains(States, State);
}

bool GameStateResource::IsPaused() const {
    return std::ranges::contains(PausedStates, Current);
}

const core::TypeDescriptor& GameStateResource::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<GameStateResource>("The game's flow state (menu, playing, game over)")
            .Field("States", &GameStateResource::States)
            .Describe("Every state of the game, in order")
            .Field("Initial", &GameStateResource::Initial)
            .Describe("State a scene with a GameStart enters on its first tick")
            .Field("PausedStates", &GameStateResource::PausedStates)
            .Describe("States that pause the game while it is in them")
            .Field("Current", &GameStateResource::Current)
            .Describe("State the game is in")
            .Field("Exited", &GameStateResource::Exited)
            .Describe("State left this tick")
            .Field("Entered", &GameStateResource::Entered)
            .Describe("State entered this tick")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& GameStartComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<GameStartComponent>(
            "Starts the game in this scene: the first tick enters the game's initial state (its title, for example). A "
            "scene without one stays in no game state until the game asks for one."
        )
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& GameStateChangeRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<GameStateChangeRequest>("Moves the game to another flow state")
            .Field("Next", &GameStateChangeRequest::Next)
            .Describe("State to enter: a name from GameState.States")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& DespawnOnExitComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<DespawnOnExitComponent>(
            "Despawns the entity and its children when the game leaves a flow state"
        )
            .Field("State", &DespawnOnExitComponent::State)
            .Describe("Game state (a name from GameState.States) whose end removes the entity")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& SceneLoadRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<SceneLoadRequest>("Loads a scene, or the current one again, once the tick ends")
            .Field("Path", &SceneLoadRequest::Path)
            .Describe("Scene to load (engine:// or game://); empty loads the current scene again")
            .Field("NextState", &SceneLoadRequest::NextState)
            .Describe("Game state entered on the tick after the load; empty keeps the state")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& GameQuitRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<GameQuitRequest>(
            "Quits the game, as a menu's Quit button does: the program ends after the frame; in the Editor play stops"
        )
            .Build();
    return Descriptor;
}

void RegisterGameStateTypes(world::World& TargetWorld) {
    TargetWorld.RegisterComponent<GameStartComponent>();
    TargetWorld.RegisterComponent<DespawnOnExitComponent>();
    TargetWorld.RegisterRequest<GameStateChangeRequest>();
    TargetWorld.RegisterRequest<SceneLoadRequest>();
    TargetWorld.RegisterRequest<GameQuitRequest>();
}

core::Result<void> SetGameStates(
    world::World& TargetWorld,
    std::vector<core::StringId> StateNames,
    core::StringId Initial,
    std::vector<core::StringId> PausedStates
) {
    if (TargetWorld.TryGetResource<GameStateResource>() != nullptr) {
        return core::Fail(core::ErrorCode::Refused, "the game already registered its game state; a game has one");
    }
    if (StateNames.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, "a game state enum needs at least one state");
    }
    if (const std::set<core::StringId> Unique(StateNames.begin(), StateNames.end());
        Unique.size() != StateNames.size()) {
        return core::Fail(core::ErrorCode::InvalidData, "game state names repeat");
    }
    if (!std::ranges::contains(StateNames, Initial)) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("initial game state '{}' is not one of the states", Initial.GetText())
        );
    }
    for (const core::StringId Paused : PausedStates) {
        if (!std::ranges::contains(StateNames, Paused)) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("paused game state '{}' is not one of the states", Paused.GetText())
            );
        }
    }
    TargetWorld.SetResource(
        GameStateResource{
            .States = std::move(StateNames),
            .Initial = Initial,
            .PausedStates = std::move(PausedStates),
        }
    );
    return {};
}

namespace {

using StateTransitionWorld = world::SystemWorld<
    world::Reads<GameStartComponent>,
    world::Writes<GameStateResource>,
    world::Sends<>,
    world::Takes<GameStateChangeRequest>>;

void TransitionGameState(StateTransitionWorld& World) {
    std::vector<GameStateChangeRequest> Requests = World.TakeRequests<GameStateChangeRequest>();
    GameStateResource* const State = World.TryGetResource<GameStateResource>();
    if (State == nullptr) {
        if (!Requests.empty()) {
            PLANA_LOG_WARN("GameStateChangeRequest dropped: the game registered no game state");
        }
        return;
    }
    State->Exited = {};
    State->Entered = {};
    core::StringId Next = State->Current;
    if (Next.IsEmpty() && World.Find<GameStartComponent>().IsValid()) {
        Next = State->Initial;
    }
    if (Requests.size() > 1) {
        PLANA_LOG_WARN(
            "{} GameStateChangeRequests in one tick; the last one ('{}') wins",
            Requests.size(),
            Requests.back().Next.GetText()
        );
    }
    if (!Requests.empty()) {
        if (State->Has(Requests.back().Next)) {
            Next = Requests.back().Next;
        } else {
            PLANA_LOG_ERROR("GameStateChangeRequest to unknown state '{}' refused", Requests.back().Next.GetText());
        }
    }
    if (Next == State->Current) {
        return;
    }
    State->Exited = std::exchange(State->Current, Next);
    State->Entered = Next;
}

using DespawnOnExitWorld = world::SystemWorld<world::Reads<GameStateResource, DespawnOnExitComponent>, world::Writes<>>;

void DespawnOnExit(DespawnOnExitWorld& World) {
    const GameStateResource* const State = World.TryGetResource<GameStateResource>();
    if (State == nullptr || State->Exited.IsEmpty()) {
        return;
    }
    World.Each<DespawnOnExitComponent>([&](world::EntityId Entity, const DespawnOnExitComponent& Despawn) {
        if (Despawn.State == State->Exited) {
            World.GetCommands().Despawn(Entity);
        }
    });
}

}  // namespace

core::Result<void> AddGameStateSystems(world::SystemScheduler& Systems) {
    core::Result<void> Added = Systems.AddSystems({
        world::MakeSystem(
            {.Name = "gameplay.state_transition",
             .Stage = world::SystemStage::StateTransition,
             .InPause = world::WhilePaused::RunsInGamePause},
            &TransitionGameState
        ),
        world::MakeSystem(
            {.Name = "gameplay.despawn_on_exit",
             .Stage = world::SystemStage::StateTransition,
             .Before = {"gameplay.apply_state_exit"},
             .InPause = world::WhilePaused::RunsInGamePause},
            &DespawnOnExit
        ),
    });
    if (!Added) {
        return Added;
    }
    return Systems.AddSyncPoint("gameplay.apply_state_exit", world::SystemStage::StateTransition);
}

}  // namespace plana::gameplay
