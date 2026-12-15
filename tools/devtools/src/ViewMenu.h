#pragma once

#include <vector>

#include "plana/devtools/DevToolsApp.h"
#include "plana/world/DebugDrawBuffer.h"

namespace plana::devtools {

void DrawViewMenu(runtime::Runtime& Engine);

void ShowPlayerStarts(runtime::Runtime& Engine);

void ToggleDebugDrawing(runtime::Runtime& Engine, world::DebugDrawParams& Hidden);

void CycleVisualizationMode(runtime::Runtime& Engine);

// Unreal-style Alt+number keys for the common Visualization modes (Alt+2 Wireframe, Alt+3 Unlit, Alt+4 Lit, ...).
// Call once per ImGui frame, outside text input.
void HandleViewHotkeys(runtime::Runtime& Engine);

void AppendViewShortcuts(std::vector<ShortcutInfo>& Out);

[[nodiscard]] const char* GetVisualizationModeBadge(const runtime::Runtime& Engine);

}  // namespace plana::devtools
