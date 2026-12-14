#pragma once

// UI actions: what a UI button asks the game to do ("memo.close", "menu.resume"). The UI never changes the game; a
// pressed button with a UiAction (plana::ui, its own world) becomes a request here:
//   GameComponentRegistrar::RegisterUiAction   the game names each action it handles; a screen naming another is a
//                                              load error
//   UiActionRequest                            the runtime sends it to the game World when the button is pressed
//   gameplay.ui_actions                        takes the requests on the next tick and writes a UiActionMessage each
//   game system                                Reads<UiActionMessage> and acts on Action (and Value)
// Agents and tests send UiActionRequest by name too, so a menu works without clicking it.

#include <string_view>
#include <type_traits>
#include <vector>

#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/world/SystemSchedulerFwd.h"

namespace plana::world {
class World;
}  // namespace plana::world

namespace plana::gameplay {

// A UI button with UiAction Action was pressed. Taken by gameplay.ui_actions.
struct UiActionRequest {
    core::StringId Action;
    // The value the widget asks for: a Slider's new value, a Checkbox's 1 (checked) or 0; 0 from a plain Button.
    f32 Value = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Written by gameplay.ui_actions on the tick it takes a UiActionRequest, also while a state pauses the game (a pause
// menu's buttons).
struct UiActionMessage {
    using IsMessage = std::true_type;

    core::StringId Action;
    // UiActionRequest::Value.
    f32 Value = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The UI actions the game handles (GameComponentRegistrar::RegisterUiAction), sorted by id.
struct UiActionNames {
    static constexpr std::string_view ResourceName = "UiActionNames";

    std::vector<core::StringId> Names;

    [[nodiscard]] bool Has(core::StringId Name) const;
};

// Registers UiActionRequest, UiActionMessage and an empty UiActionNames (Runtime::RegisterEngineComponents).
void RegisterUiActionTypes(world::World& TargetWorld);
// Adds Name to the World's UiActionNames; an empty name or one with spaces is refused.
[[nodiscard]] core::Result<void> AddUiActionName(world::World& TargetWorld, std::string_view Name);

// The UI action system (AGENTS.md rule `scheduled-systems`); the runtime's stage table orders it.
//   gameplay.ui_actions (Input): takes UiActionRequest and writes UiActionMessage; while tools pause the game the
//   requests wait
[[nodiscard]] core::Result<void> AddUiActionSystems(world::SystemScheduler& Systems);

}  // namespace plana::gameplay
