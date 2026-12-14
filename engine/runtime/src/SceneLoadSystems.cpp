#include "SceneLoadSystems.h"

#include <optional>
#include <utility>
#include <vector>

#include "plana/core/Log.h"
#include "plana/gameplay/SaveGame.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/World.h"

namespace plana::runtime {

namespace {

using SceneLoadWorld = world::SystemWorld<
    world::Reads<>,
    world::Writes<PendingSceneLoad>,
    world::Sends<>,
    world::Takes<gameplay::SceneLoadRequest>>;

void TakeSceneLoad(SceneLoadWorld& World) {
    std::vector<gameplay::SceneLoadRequest> Requests = World.TakeRequests<gameplay::SceneLoadRequest>();
    if (Requests.empty()) {
        return;
    }
    if (Requests.size() > 1) {
        PLANA_LOG_WARN(
            Runtime,
            "{} SceneLoadRequests in one tick; the last one ('{}') wins",
            Requests.size(),
            Requests.back().Path.IsSet() ? Requests.back().Path.GetPath() : std::string("current scene")
        );
    }
    World.GetResource<PendingSceneLoad>().Request = std::move(Requests.back());
}

using SaveGameWorld = world::SystemWorld<
    world::Reads<>,
    world::Writes<PendingSaveGame>,
    world::Sends<>,
    world::Takes<gameplay::SaveGameRequest, gameplay::LoadGameRequest>>;

// The slot of the last request, warning when a tick sent more than one.
template <typename RequestType>
[[nodiscard]] std::optional<core::StringId> TakeLastSlot(SaveGameWorld& World) {
    const std::vector<RequestType> Requests = World.TakeRequests<RequestType>();
    if (Requests.empty()) {
        return std::nullopt;
    }
    if (Requests.size() > 1) {
        PLANA_LOG_WARN(
            Runtime,
            "{} {}s in one tick; the last one (slot '{}') wins",
            Requests.size(),
            RequestType::DescribeType().Name,
            Requests.back().Slot.GetText()
        );
    }
    return Requests.back().Slot;
}

void TakeSaveGame(SaveGameWorld& World) {
    PendingSaveGame& Pending = World.GetResource<PendingSaveGame>();
    if (std::optional<core::StringId> Slot = TakeLastSlot<gameplay::SaveGameRequest>(World)) {
        Pending.SaveSlot = Slot;
    }
    if (std::optional<core::StringId> Slot = TakeLastSlot<gameplay::LoadGameRequest>(World)) {
        Pending.LoadSlot = Slot;
    }
}

}  // namespace

core::Result<void> AddSceneLoadSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    PendingSceneLoad& Pending,
    PendingSaveGame& PendingSave
) {
    TargetWorld.SetService(Pending);
    TargetWorld.SetService(PendingSave);
    if (core::Result<void> Added = Systems.AddSystem(
            world::MakeSystem(
                {.Name = "runtime.scene_load", .Stage = world::SystemStage::StateTransition},
                &TakeSceneLoad
            )
        );
        !Added) {
        return Added;
    }
    return Systems.AddSystem(
        world::MakeSystem({.Name = "runtime.save_game", .Stage = world::SystemStage::StateTransition}, &TakeSaveGame)
    );
}

}  // namespace plana::runtime
