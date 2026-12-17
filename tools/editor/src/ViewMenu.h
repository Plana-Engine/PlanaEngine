#pragma once

#include <vector>

#include "EditorShell.h"
#include "plana/editor/EditorApp.h"
#include "plana/platform/InputFrame.h"
#include "plana/world/DebugDrawBuffer.h"

namespace plana::editor {

// View > Visualization Mode and View > Show of the Editor shell.
[[nodiscard]] std::vector<ShellMenuRow> ListVisualizationRows(runtime::Runtime& Engine);
[[nodiscard]] std::vector<ShellMenuRow> ListShowRows(runtime::Runtime& Engine);

void ShowPlayerStarts(runtime::Runtime& Engine);

void ToggleDebugDrawing(runtime::Runtime& Engine, world::DebugDrawParams& Hidden);

void CycleVisualizationMode(runtime::Runtime& Engine);

// Unreal-style Alt+number keys for the common Visualization modes (Alt+2 Wireframe, Alt+3 Unlit, Alt+4 Lit, ...).
// Call once per frame, outside text input.
void HandleViewHotkeys(runtime::Runtime& Engine, const platform::InputFrame& Input);

void AppendViewShortcuts(std::vector<ShortcutInfo>& Out);

[[nodiscard]] const char* GetVisualizationModeBadge(const runtime::Runtime& Engine);

}  // namespace plana::editor
