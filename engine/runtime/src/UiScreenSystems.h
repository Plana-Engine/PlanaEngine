#pragma once

#include <string_view>
#include <vector>

#include "plana/core/Result.h"
#include "plana/gameplay/UiScreen.h"
#include "plana/world/SystemSchedulerFwd.h"

namespace plana::world {
class World;
}  // namespace plana::world

namespace plana::runtime {

struct PendingUiScreens {
    static constexpr std::string_view ServiceName = "PendingUiScreens";

    std::vector<gameplay::CloseScreenRequest> Closes;
    std::vector<gameplay::OpenScreenRequest> Opens;
};

[[nodiscard]] core::Result<void> AddUiScreenSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    PendingUiScreens& Pending
);

}  // namespace plana::runtime
