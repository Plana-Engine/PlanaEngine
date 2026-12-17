#pragma once

// UI actions: what a UI button asks the game to do ("memo.close", "menu.resume"). The UI never changes the game; a
// pressed button with a UiAction (plana::ui, its own world) becomes a request here:
//   GameComponentRegistrar::RegisterUiAction   the game names each action it handles; a screen naming another is a
//                                              load error
//   UiActionRequest                            the runtime sends it to the game World when the button is pressed
//   gameplay.ui_actions                        takes the requests on the next tick and writes a UiActionMessage each
//   game system                                Reads<UiActionMessage> and acts on Action (and Input, Text
//                                              or Item)
// Agents and tests send UiActionRequest by name too, so a menu works without clicking it.

#include <optional>
#include <string>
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

struct UiActionRequest {
    core::StringId Action;
    f32 Input = 0.0f;
    std::string Text;
    std::optional<u32> Item;
    core::StringId List;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct UiActionMessage {
    using IsMessage = std::true_type;

    core::StringId Action;
    f32 Input = 0.0f;
    std::string Text;
    std::optional<u32> Item;
    core::StringId List;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct UiActionNames {
    static constexpr std::string_view ResourceName = "UiActionNames";

    std::vector<core::StringId> Names;

    [[nodiscard]] bool Has(core::StringId Name) const;
};

void RegisterUiActionTypes(world::World& TargetWorld);
[[nodiscard]] core::Result<void> AddUiActionName(world::World& TargetWorld, std::string_view Name);

[[nodiscard]] core::Result<void> AddUiActionSystems(world::SystemScheduler& Systems);

}  // namespace plana::gameplay
