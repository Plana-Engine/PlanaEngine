#include "UiScreenSystems.h"

#include <utility>

#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/World.h"

namespace plana::runtime {

namespace {

using UiScreenWorld = world::SystemWorld<
    world::Reads<>,
    world::Writes<PendingUiScreens>,
    world::Sends<>,
    world::Takes<gameplay::OpenScreenRequest, gameplay::CloseScreenRequest>>;

void TakeUiScreens(UiScreenWorld& World) {
    PendingUiScreens& Pending = World.GetResource<PendingUiScreens>();
    for (gameplay::CloseScreenRequest& Request : World.TakeRequests<gameplay::CloseScreenRequest>()) {
        Pending.Closes.push_back(std::move(Request));
    }
    for (gameplay::OpenScreenRequest& Request : World.TakeRequests<gameplay::OpenScreenRequest>()) {
        Pending.Opens.push_back(std::move(Request));
    }
}

}  // namespace

core::Result<void> AddUiScreenSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    PendingUiScreens& Pending
) {
    TargetWorld.SetService(Pending);
    return Systems.AddSystem(
        world::MakeSystem({.Name = "runtime.ui_screens", .Stage = world::SystemStage::StateTransition}, &TakeUiScreens)
    );
}

}  // namespace plana::runtime
