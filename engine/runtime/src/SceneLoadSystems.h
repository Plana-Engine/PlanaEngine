#pragma once

#include <optional>
#include <string_view>

#include "plana/core/Result.h"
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

// The scene load system (AGENTS.md rule `scheduled-systems`); the runtime's stage table orders it.
//   runtime.scene_load (StateTransition): takes SceneLoadRequest (the last one of a tick wins) into Pending
// Puts Pending in TargetWorld as an engine service; Pending must outlive TargetWorld's use of it.
[[nodiscard]] core::Result<void> AddSceneLoadSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    PendingSceneLoad& Pending
);

}  // namespace plana::runtime
