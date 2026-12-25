#pragma once

#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "TestPaths.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Result.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/ui/UiStyle.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/World.h"

namespace plana::test {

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

inline core::Result<ui::UiStyles> ReadUiStyles(std::span<const core::Json> Files) {
    ui::UiStylesRead Read = ui::UiStyles::FromJson(Files, ui::UiStyles{});
    if (!Read.Problems.empty()) {
        return core::Fail(std::move(Read.Problems.front()));
    }
    return std::move(Read.Styles);
}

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

inline core::StringId AddTextStyle(ui::UiWorld& Ui, std::string_view Name, const ui::UiTextStyle& Style) {
    const core::StringId Id = core::StringId::FromText(Name);
    Ui.GetWorld().TryGetResource<ui::UiStyles>()->TextStyles.insert_or_assign(Id, Style);
    return Id;
}

}  // namespace plana::test
