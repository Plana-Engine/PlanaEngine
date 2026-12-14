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

// The screens a tick asked to open and close, as an engine service (plana/world/EngineService.h): runtime.ui_screens
// puts the tick's requests here, and the runtime applies them to the UI as soon as that tick ends
// (Runtime::ApplyPendingUiScreens), so it is empty between ticks.
struct PendingUiScreens {
    static constexpr std::string_view ServiceName = "PendingUiScreens";

    std::vector<gameplay::CloseScreenRequest> Closes;
    std::vector<gameplay::OpenScreenRequest> Opens;
};

// The UI screen system (AGENTS.md rule `scheduled-systems`); the runtime's stage table orders it.
//   runtime.ui_screens (StateTransition): takes OpenScreenRequest and CloseScreenRequest into Pending
// Puts Pending in TargetWorld as an engine service; Pending must outlive TargetWorld's use of it.
[[nodiscard]] core::Result<void> AddUiScreenSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    PendingUiScreens& Pending
);

}  // namespace plana::runtime
