#pragma once

#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>

#include "UiSystems.h"
#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/StringId.h"
#include "plana/ui/UiStyle.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/World.h"

namespace plana::ui {

// A .ui.json screen that was read and checked: its entities, with the list templates they use.
struct ScreenFile {
    std::string Path;
    core::Json Scene;
    UiInputMode InputMode = UiInputMode::Game;
    core::StringId CancelAction;
    std::optional<core::Json> PreviewItem;
    UiListTemplates Templates;
};

// What a screen file is checked against.
struct ScreenRules {
    UiPurpose Purpose = UiPurpose::Runtime;
    const UiFileReader& ReadFile;
    const world::World& UiEntities;
    const world::World* Game = nullptr;
    const std::set<std::string, std::less<>>& Components;
    const UiStyles& Styles;
    std::span<const core::StringId> ActionNames;
};

[[nodiscard]] core::Result<ScreenFile> ReadScreenFile(
    const ScreenRules& Rules,
    std::string_view Path,
    const core::Json& Screen
);
[[nodiscard]] core::Result<void> CheckScreenStyles(const core::Json& Screen, const UiStyles& Styles);
// Strings are the default language's: every key and {argument} of the screen's texts is one of theirs.
[[nodiscard]] core::Result<void> CheckScreenTexts(const core::Json& Screen, const UiStrings& Strings);

}  // namespace plana::ui
