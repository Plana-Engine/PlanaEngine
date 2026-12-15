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

struct PendingSceneLoad {
    static constexpr std::string_view ServiceName = "PendingSceneLoad";

    std::optional<gameplay::SceneLoadRequest> Request;
};

struct PendingSaveGame {
    static constexpr std::string_view ServiceName = "PendingSaveGame";

    std::optional<core::StringId> SaveSlot;
    std::optional<core::StringId> LoadSlot;
};

[[nodiscard]] core::Result<void> AddSceneLoadSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    PendingSceneLoad& Pending,
    PendingSaveGame& PendingSave
);

}  // namespace plana::runtime
