#pragma once

// Game flow state (Bevy's States): the game declares one enum of the states it moves through (Menu, Playing,
// GameOver) with GameComponentRegistrar::RegisterGameState. The engine keeps the current state in the GameStateResource
// resource and changes it only in the StateTransition stage, from a GameStateChangeRequest that a game system sends
// (Sends<>) or an agent sends (world_send_request); the last request of a tick wins. Game systems run only in one state
// (GameSystemRegistrar::AddInState) or once on entering or leaving it (AddOnEnter / AddOnExit), and an entity with
// DespawnOnExitComponent is despawned, with its children, when the game leaves that state.
//
// One tick's transition, in the StateTransition stage:
//   gameplay.state_transition   takes the request; GameStateResource says what was left (Exited) and entered (Entered)
//   OnExit systems              of the state left
//   gameplay.despawn_on_exit    queues the despawn of the entities of the state left
//   gameplay.apply_state_exit   sync point: they are gone
//   OnEnter systems             of the state entered
//   sync point                  the stage's queued spawns and despawns apply
// The first tick enters the initial state the same way (OnEnter runs; nothing is left), or the requested state when a
// GameStateChangeRequest came before it (the initial state is then never entered nor left).
//
// A state registered as paused (an Esc menu: RegisterGameState(FlowState::Menu, {FlowState::Paused})) pauses the game:
// from the tick after it is entered until it is left, every tick is a paused one (world::FixedTime::IsPaused), of the
// game's systems only the state's own AddInState systems run, and the UI keeps its real-time clock. It is the same
// paused tick tools make (Runtime::SetSimulationPaused), held apart from theirs: neither pause ends the other.

#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include "plana/core/AssetPath.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/StringId.h"
#include "plana/world/SystemSchedulerFwd.h"

namespace plana::world {
class World;
}  // namespace plana::world

namespace plana::gameplay {

template <typename StateEnum>
    requires std::is_enum_v<StateEnum>
[[nodiscard]] core::StringId GameStateName(StateEnum State) {
    return core::StringId::FromText(core::EnumName(State));
}

struct GameStateResource {
    static constexpr std::string_view ResourceName = "GameState";

    std::vector<core::StringId> States;
    core::StringId Initial;
    std::vector<core::StringId> PausedStates;
    core::StringId Current;
    core::StringId Exited;
    core::StringId Entered;

    [[nodiscard]] bool Has(core::StringId State) const;
    [[nodiscard]] bool IsPaused() const;
    template <typename StateEnum>
        requires std::is_enum_v<StateEnum>
    [[nodiscard]] bool IsIn(StateEnum State) const {
        return Current == GameStateName(State);
    }

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct GameStateChangeRequest {
    core::StringId Next;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

template <typename StateEnum>
    requires std::is_enum_v<StateEnum>
[[nodiscard]] GameStateChangeRequest ChangeGameState(StateEnum Next) {
    return GameStateChangeRequest{.Next = GameStateName(Next)};
}

struct SceneLoadRequest {
    core::ScenePath Path;
    core::StringId NextState;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct DespawnOnExitComponent {
    core::StringId State;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

void RegisterGameStateTypes(world::World& TargetWorld);

[[nodiscard]] core::Result<void> SetGameStates(
    world::World& TargetWorld,
    std::vector<core::StringId> StateNames,
    core::StringId Initial,
    std::vector<core::StringId> PausedStates = {}
);

[[nodiscard]] core::Result<void> AddGameStateSystems(world::SystemScheduler& Systems);

}  // namespace plana::gameplay
