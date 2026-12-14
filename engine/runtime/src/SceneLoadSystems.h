#pragma once

#include <optional>
#include <string_view>

#include "plana/core/Result.h"
#include "plana/core/StringId.h"
#include "plana/gameplay/GameState.h"
#include "plana/world/SystemSchedulerFwd.h"

namespace plana::world {
class World;
}  // namespace plana::world

namespace plana::runtime {

// The scene load a tick asked for, as an engine service (plana/world/EngineService.h): runtime.scene_load puts the
// tick's SceneLoadRequest here, and the runtime loads it as soon as that tick ends (Runtime::ApplyPendingSceneLoad),
// so it is empty between ticks.
struct PendingSceneLoad {
    static constexpr std::string_view ServiceName = "PendingSceneLoad";

    std::optional<gameplay::SceneLoadRequest> Request;
};

// The save slots a tick asked to write and load (plana/gameplay/SaveGame.h), as an engine service: runtime.save_game
// puts them here, and the runtime writes, then loads, as soon as that tick ends (Runtime::ApplyPendingSaveGame), so
// both are empty between ticks.
struct PendingSaveGame {
    static constexpr std::string_view ServiceName = "PendingSaveGame";

    std::optional<core::StringId> SaveSlot;
    std::optional<core::StringId> LoadSlot;
};

// The scene load and save game systems (AGENTS.md rule `scheduled-systems`); the runtime's stage table orders them.
//   runtime.scene_load (StateTransition): takes SceneLoadRequest (the last one of a tick wins) into Pending
//   runtime.save_game (StateTransition): takes SaveGameRequest and LoadGameRequest (the last of each wins) into
//                                        PendingSave
// Puts Pending and PendingSave in TargetWorld as engine services; they must outlive TargetWorld's use of them.
[[nodiscard]] core::Result<void> AddSceneLoadSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    PendingSceneLoad& Pending,
    PendingSaveGame& PendingSave
);

}  // namespace plana::runtime
