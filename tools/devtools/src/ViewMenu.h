#pragma once

#include <vector>

#include "plana/devtools/DevToolsApp.h"
#include "plana/runtime/RenderLookTuningForward.h"

namespace plana::devtools {

// DevTools "View" menu: the "render" Tuning Visualization mode (what the viewport shows) and the debug-draw show flags
// (physics colliders, skeleton, ...). Changes are live only; they reach a tuning file only when the render Tuning is
// saved for another change.
void DrawViewMenu(runtime::RenderTuningStore& Tuning);

// Unreal-style Alt+number keys for the common Visualization modes (Alt+2 Wireframe, Alt+3 Unlit, Alt+4 Lit, ...).
// Call once per ImGui frame, outside text input.
void HandleViewHotkeys(runtime::RenderTuningStore& Tuning);

// The Alt+number keys above as Shortcuts window rows (group "View").
void AppendViewShortcuts(std::vector<ShortcutInfo>& Out);

// Menu bar label of the active mode ("" for Lit), so a non-Lit viewport is never mistaken for the real image.
[[nodiscard]] const char* GetVisualizationModeBadge(const runtime::RenderTuningStore& Tuning);

}  // namespace plana::devtools
