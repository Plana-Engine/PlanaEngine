#pragma once

// A panel still drawn with Dear ImGui fills its Editor shell page as a plain window (EditorShell draws the tab), until
// the panel moves to plana::ui.

#include <imgui.h>

namespace plana::editor {

inline constexpr ImGuiWindowFlags PageWindowFlags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
    ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking |
    ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus;

}  // namespace plana::editor
