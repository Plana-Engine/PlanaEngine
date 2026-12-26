#pragma once

#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/platform/Platform.h"

namespace plana::editor {

// How a person left the Editor. The next start brings it back; losing the file loses only this.
struct EditorLayout {
    // The panels a splitter resized and the tab each tab row shows, by the names in shell.ui.json.
    std::map<std::string, f32> PanelSizes;
    std::map<std::string, std::string> SelectedTabs;
    bool BottomPanelShown = true;
    bool EngineContentShown = false;
    // FieldSections::Flipped of Details.
    std::set<std::string, std::less<>> FlippedSections;
    // The scenes opened last in each game, newest first.
    std::map<std::string, std::vector<std::string>, std::less<>> RecentScenes;
    std::optional<platform::WindowPlacement> Window;

    bool operator==(const EditorLayout&) const = default;

    void AddRecentScene(std::string_view Game, const std::string& ScenePath);
};

// The starting layout when File is missing or cannot be read.
[[nodiscard]] EditorLayout ReadEditorLayout(const std::filesystem::path& File);
[[nodiscard]] core::Result<void> WriteEditorLayout(const std::filesystem::path& File, const EditorLayout& Layout);

}  // namespace plana::editor
