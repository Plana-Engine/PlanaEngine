#pragma once

#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "TestPaths.h"
#include "plana/core/Math.h"
#include "plana/core/Result.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/World.h"

namespace plana::test {

// Reads engine:// paths from the repository's content/ folder, as the runtime's file system does, for UI worlds made
// without a Runtime.
inline ui::UiFileReader MakeContentFileReader() {
    return [](std::string_view Path) -> core::Result<std::vector<u8>> {
        constexpr std::string_view Prefix = "engine://";
        if (!Path.starts_with(Prefix)) {
            return core::Fail(core::ErrorCode::NotFound, std::format("'{}' is not an engine:// path", Path));
        }
        std::ifstream File(GetContentDirectory() / std::string(Path.substr(Prefix.size())), std::ios::binary);
        if (!File) {
            return core::Fail(core::ErrorCode::NotFound, std::format("'{}' does not exist", Path));
        }
        return std::vector<u8>(std::istreambuf_iterator<char>(File), std::istreambuf_iterator<char>());
    };
}

// Adds (or replaces) a panel style, for tests that draw boxes in exact colors, and returns its name.
inline core::StringId AddPanelStyle(
    ui::UiWorld& Ui,
    std::string_view Name,
    std::optional<core::Vec4> BackgroundColor,
    std::optional<core::Vec4> BorderColor = std::nullopt
) {
    const core::StringId Id = core::StringId::FromText(Name);
    Ui.GetWorld().TryGetResource<ui::UiStyles>()->PanelStyles.insert_or_assign(
        Id,
        ui::UiPanelStyle{.BackgroundColor = BackgroundColor, .BorderColor = BorderColor}
    );
    return Id;
}

// Adds (or replaces) a text style and returns its name.
inline core::StringId AddTextStyle(ui::UiWorld& Ui, std::string_view Name, const ui::UiTextStyle& Style) {
    const core::StringId Id = core::StringId::FromText(Name);
    Ui.GetWorld().TryGetResource<ui::UiStyles>()->TextStyles.insert_or_assign(Id, Style);
    return Id;
}

}  // namespace plana::test
