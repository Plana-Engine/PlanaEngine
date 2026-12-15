#pragma once

// UI screens the game opens and closes (plana::ui shows them in its own world). A game system sends
//   OpenScreenRequest{.Path = UiScreenPath("game://ui/pause_menu.ui.json")}
// and the screen opens over the open ones once the tick ends; CloseScreenRequest closes it again. A menu screen
// ("input_mode": "menu") takes all input while it is open; its buttons answer through UiActionMessage
// (plana/gameplay/UiAction.h).

#include "plana/core/AssetPath.h"
#include "plana/core/Reflection.h"

namespace plana::world {
class World;
}  // namespace plana::world

namespace plana::gameplay {

struct OpenScreenRequest {
    core::UiScreenPath Path;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct CloseScreenRequest {
    core::UiScreenPath Path;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

void RegisterUiScreenTypes(world::World& TargetWorld);

}  // namespace plana::gameplay
