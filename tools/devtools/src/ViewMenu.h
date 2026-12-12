#pragma once

#include <vector>

#include "plana/devtools/DevToolsApp.h"
#include "plana/world/DebugDrawBuffer.h"

namespace plana::devtools {

// DevTools "View" menu: the "render" Tuning Visualization mode (what the viewport shows) and the "debug_draw" Tuning
// show flags (physics colliders, skeleton, ...). Changes are live only; they reach a tuning file only when that Tuning
// is saved for another change.
void DrawViewMenu(runtime::Runtime& Engine);

// Turns View > Show > Player Starts on: DevTools opens with them shown, as an editor shows where players start.
void ShowPlayerStarts(runtime::Runtime& Engine);

// F6: any debug drawing on -> all off (remembered in Hidden); all off -> the remembered set back on, or physics
// colliders and the humanoid skeleton when nothing was remembered.
void ToggleDebugDrawing(runtime::Runtime& Engine, world::DebugDrawParams& Hidden);

// F3: the next mode in View > Visualization Mode order, back to the first after the last.
void CycleVisualizationMode(runtime::Runtime& Engine);

// Unreal-style Alt+number keys for the common Visualization modes (Alt+2 Wireframe, Alt+3 Unlit, Alt+4 Lit, ...).
// Call once per ImGui frame, outside text input.
void HandleViewHotkeys(runtime::Runtime& Engine);

// The Alt+number keys above as Shortcuts window rows (group "View").
void AppendViewShortcuts(std::vector<ShortcutInfo>& Out);

// Menu bar label of the active mode ("" for Lit), so a non-Lit viewport is never mistaken for the real image.
[[nodiscard]] const char* GetVisualizationModeBadge(const runtime::Runtime& Engine);

}  // namespace plana::devtools
