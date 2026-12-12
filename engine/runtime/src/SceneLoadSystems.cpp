#include "SceneLoadSystems.h"

#include <utility>
#include <vector>

#include "plana/core/Log.h"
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

}  // namespace

core::Result<void> AddSceneLoadSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    PendingSceneLoad& Pending
) {
    TargetWorld.SetService(Pending);
    return Systems.AddSystem(
        world::MakeSystem({.Name = "runtime.scene_load", .Stage = world::SystemStage::StateTransition}, &TakeSceneLoad)
    );
}

}  // namespace plana::runtime
