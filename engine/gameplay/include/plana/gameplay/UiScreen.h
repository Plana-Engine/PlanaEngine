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

// Opens the screen at Path over the open ones once the tick ends. Taken by runtime.ui_screens; a screen already open
// stays as it is, and one that does not load is logged and skipped. The closes of a tick apply before its opens.
struct OpenScreenRequest {
    core::UiScreenPath Path;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Closes the open screen at Path once the tick ends; the focus returns to the screen now on top. Taken by
// runtime.ui_screens; a screen that is not open is logged and skipped.
struct CloseScreenRequest {
    core::UiScreenPath Path;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Registers OpenScreenRequest and CloseScreenRequest (Runtime::RegisterEngineComponents).
void RegisterUiScreenTypes(world::World& TargetWorld);

}  // namespace plana::gameplay
