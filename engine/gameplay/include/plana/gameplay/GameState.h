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
//   gameplay.despawn_on_exit    despawns the entities of the state left
//   OnEnter systems             of the state entered
//   sync point                  the stage's queued spawns and despawns apply
// The first tick enters the initial state the same way (OnEnter runs; nothing is left).

#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include "plana/core/EnumNames.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/world/SystemSchedulerFwd.h"

namespace plana::world {
class World;
}  // namespace plana::world

namespace plana::gameplay {

// The game's flow state, written only by gameplay.state_transition; game systems read it (Reads<GameStateResource>).
// States are the enum's enumerator names (core::EnumName), so files, agents and Inspect name them as the game's code
// does.
struct GameStateResource {
    static constexpr std::string_view ResourceName = "GameState";

    // Every state of the game's enum, in declaration order.
    std::vector<std::string> States;
    // The state the first tick enters.
    std::string Initial;
    // The state the game is in; empty before the first tick.
    std::string Current;
    // This tick's transition: the state left and the state entered, set by gameplay.state_transition and empty on
    // ticks that change nothing (Exited is empty when the first tick enters Initial).
    std::string Exited;
    std::string Entered;

    [[nodiscard]] bool Has(std::string_view State) const;
    // True while the game is in State, a value of the enum the game registered.
    template <typename StateEnum>
        requires std::is_enum_v<StateEnum>
    [[nodiscard]] bool IsIn(StateEnum State) const {
        return Current == core::EnumName(State);
    }

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Moves the game to Next (an enumerator name of its state enum) in this tick's StateTransition stage. Taken by
// gameplay.state_transition; the last one of a tick wins, and an unknown name is refused with a log line.
struct GameStateChangeRequest {
    std::string Next;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The request a game system sends to move the game to Next: WorldRef.SendRequest(ChangeGameState(MyState::GameOver)).
template <typename StateEnum>
    requires std::is_enum_v<StateEnum>
[[nodiscard]] GameStateChangeRequest ChangeGameState(StateEnum Next) {
    return GameStateChangeRequest{.Next = std::string(core::EnumName(Next))};
}

// Loads Path, or loads the scene the game is in again when Path is empty (a restart), once the tick ends; the game
// state survives the load, and NextState (a state name; empty keeps the state) is entered on the tick after it, with
// its OnExit and OnEnter systems. Taken by runtime.scene_load; the last one of a tick wins.
//   Restart: WorldRef.SendRequest(SceneLoadRequest{.NextState = "Playing"})
struct SceneLoadRequest {
    std::string Path;
    std::string NextState;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Despawns the entity, with its children, when the game leaves State (Bevy's DespawnOnExit): what exists only in one
// state, such as the menu's camera or a round's pickups.
struct DespawnOnExitComponent {
    std::string State;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Registers DespawnOnExitComponent, GameStateChangeRequest and SceneLoadRequest (Runtime::Initialize).
void RegisterGameStateTypes(world::World& TargetWorld);

// Puts the GameStateResource of a game whose states are StateNames into TargetWorld, starting in Initial on the first
// tick (GameComponentRegistrar::RegisterGameState). Refused when the names are empty or repeat, when Initial is not
// one of them, or when the World already has a game state.
[[nodiscard]] core::Result<void> SetGameStates(
    world::World& TargetWorld,
    std::vector<std::string> StateNames,
    std::string Initial
);

// The game state systems (AGENTS.md rule `scheduled-systems`); the runtime's stage table orders them.
//   gameplay.state_transition (StateTransition): takes GameStateChangeRequest and moves GameStateResource
//   gameplay.despawn_on_exit (StateTransition): despawns the DespawnOnExitComponent entities of the state left
[[nodiscard]] core::Result<void> AddGameStateSystems(world::SystemScheduler& Systems);

}  // namespace plana::gameplay
