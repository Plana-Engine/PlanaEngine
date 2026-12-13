#include "plana/gameplay/GameState.h"

#include <algorithm>
#include <format>
#include <set>
#include <utility>
#include <vector>

#include "plana/core/Log.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace plana::gameplay {

bool GameStateResource::Has(core::StringId State) const {
    return std::ranges::find(States, State) != States.end();
}

bool GameStateResource::IsPaused() const {
    return std::ranges::find(PausedStates, Current) != PausedStates.end();
}

const core::TypeDescriptor& GameStateResource::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<GameStateResource>("GameState", "The game's flow state (menu, playing, game over)")
            .Field("States", &GameStateResource::States, core::FieldFlags::Default, "Every state of the game, in order")
            .Field("Initial", &GameStateResource::Initial, core::FieldFlags::Default, "State the first tick enters")
            .Field(
                "PausedStates",
                &GameStateResource::PausedStates,
                core::FieldFlags::Default,
                "States that pause the game while it is in them"
            )
            .Field("Current", &GameStateResource::Current, core::FieldFlags::Default, "State the game is in")
            .Field("Exited", &GameStateResource::Exited, core::FieldFlags::Default, "State left this tick")
            .Field("Entered", &GameStateResource::Entered, core::FieldFlags::Default, "State entered this tick")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& GameStateChangeRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<GameStateChangeRequest>("GameStateChangeRequest", "Moves the game to another flow state")
            .Field(
                "Next",
                &GameStateChangeRequest::Next,
                core::FieldFlags::Default,
                "State to enter: a name from GameState.States"
            )
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& DespawnOnExitComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<DespawnOnExitComponent>(
            "DespawnOnExit",
            "Despawns the entity and its children when the game leaves a flow state"
        )
            .Field(
                "State",
                &DespawnOnExitComponent::State,
                core::FieldFlags::Default,
                "Game state (a name from GameState.States) whose end removes the entity"
            )
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& SceneLoadRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<SceneLoadRequest>(
            "SceneLoadRequest",
            "Loads a scene, or the current one again, once the tick ends"
        )
            .Field(
                "Path",
                &SceneLoadRequest::Path,
                core::FieldFlags::Default,
                "Scene to load (engine:// or game://); empty loads the current scene again"
            )
            .Field(
                "NextState",
                &SceneLoadRequest::NextState,
                core::FieldFlags::Default,
                "Game state entered on the tick after the load; empty keeps the state"
            )
            .Build();
    return Descriptor;
}

void RegisterGameStateTypes(world::World& TargetWorld) {
    TargetWorld.RegisterComponent<DespawnOnExitComponent>();
    TargetWorld.RegisterRequest<GameStateChangeRequest>();
    TargetWorld.RegisterRequest<SceneLoadRequest>();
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
    if (std::ranges::find(StateNames, Initial) == StateNames.end()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("initial game state '{}' is not one of the states", Initial.GetText())
        );
    }
    for (const core::StringId Paused : PausedStates) {
        if (std::ranges::find(StateNames, Paused) == StateNames.end()) {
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

// The game's flow is game logic: while tools pause the game it neither enters its first state nor changes state, and
// requests for another state wait.

using StateTransitionWorld = world::SystemWorld<
    world::Reads<world::FixedTime>,
    world::Writes<GameStateResource>,
    world::Sends<>,
    world::Takes<GameStateChangeRequest>>;

void TransitionGameState(StateTransitionWorld& World) {
    if (World.GetResource<world::FixedTime>().IsPausedByTools()) {
        return;
    }
    std::vector<GameStateChangeRequest> Requests = World.TakeRequests<GameStateChangeRequest>();
    GameStateResource* const State = World.TryGetResource<GameStateResource>();
    if (State == nullptr) {
        if (!Requests.empty()) {
            PLANA_LOG_WARN(Gameplay, "GameStateChangeRequest dropped: the game registered no game state");
        }
        return;
    }
    State->Exited = {};
    State->Entered = {};
    // The first tick enters the initial state, or the requested one when a request came before it.
    core::StringId Next = State->Current.IsEmpty() ? State->Initial : State->Current;
    if (Requests.size() > 1) {
        PLANA_LOG_WARN(
            Gameplay,
            "{} GameStateChangeRequests in one tick; the last one ('{}') wins",
            Requests.size(),
            Requests.back().Next.GetText()
        );
    }
    if (!Requests.empty()) {
        if (State->Has(Requests.back().Next)) {
            Next = Requests.back().Next;
        } else {
            PLANA_LOG_ERROR(
                Gameplay,
                "GameStateChangeRequest to unknown state '{}' refused",
                Requests.back().Next.GetText()
            );
        }
    }
    if (Next == State->Current) {
        return;
    }
    State->Exited = std::exchange(State->Current, Next);
    State->Entered = Next;
}

using DespawnOnExitWorld =
    world::SystemWorld<world::Reads<world::FixedTime, GameStateResource, DespawnOnExitComponent>, world::Writes<>>;

void DespawnOnExit(DespawnOnExitWorld& World) {
    const GameStateResource* const State = World.TryGetResource<GameStateResource>();
    if (World.GetResource<world::FixedTime>().IsPausedByTools() || State == nullptr || State->Exited.IsEmpty()) {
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
    if (core::Result<void> Added = Systems.AddSystem(
            world::MakeSystem(
                {.Name = "gameplay.state_transition", .Stage = world::SystemStage::StateTransition},
                &TransitionGameState
            )
        );
        !Added) {
        return Added;
    }
    if (core::Result<void> Added = Systems.AddSystem(
            world::MakeSystem(
                {.Name = "gameplay.despawn_on_exit", .Stage = world::SystemStage::StateTransition},
                &DespawnOnExit
            )
        );
        !Added) {
        return Added;
    }
    return Systems.AddSyncPoint("gameplay.apply_state_exit", world::SystemStage::StateTransition);
}

}  // namespace plana::gameplay
