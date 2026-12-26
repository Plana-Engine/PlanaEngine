#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/core/UiControlValue.h"
#include "plana/world/SystemSchedulerFwd.h"

namespace plana::world {
class World;
}  // namespace plana::world

namespace plana::gameplay {

struct UiActionRequest {
    core::StringId Action;
    core::UiControlValue Value;
    std::string Text;
    std::optional<u32> Item;
    core::StringId List;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct UiActionMessage {
    using IsMessage = std::true_type;

    core::StringId Action;
    core::UiControlValue Value;
    std::string Text;
    std::optional<u32> Item;
    core::StringId List;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct UiActionNames {
    static constexpr bool IsEngineResource = true;

    std::vector<core::StringId> Names;

    [[nodiscard]] bool Has(core::StringId Name) const;
};

void RegisterUiActionTypes(world::World& TargetWorld);
[[nodiscard]] core::Result<void> AddUiActionName(world::World& TargetWorld, std::string_view Name);

[[nodiscard]] core::Result<void> AddUiActionSystems(world::SystemScheduler& Systems);

}  // namespace plana::gameplay
