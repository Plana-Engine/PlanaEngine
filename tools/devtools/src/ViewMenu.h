#pragma once

#include <vector>

#include "plana/devtools/DevToolsApp.h"
#include "plana/runtime/RenderLookTuningForward.h"

namespace plana::devtools {

// DevTools "View" menu: the "render" Tuning Visualization mode (what the viewport shows), quality tier and the
// debug-draw show flags (physics colliders, skeleton, ...). Changes are live only; they reach a tuning file only when
// the render Tuning is saved for another change.
void DrawViewMenu(runtime::RenderTuningStore& Tuning);

// The View > Show debug-draw flags, as a set F6 turns off and back on.
struct DebugDrawFlags {
    bool PhysicsColliders = false;
    bool PhysicsContacts = false;
    bool PhysicsVelocities = false;
    bool PhysicsConstraints = false;
    bool HumanoidSkeleton = false;
    bool WorldOriginAxes = false;
};

// F6: any debug drawing on -> all off (remembered in Hidden); all off -> the remembered set back on, or physics
// colliders and the humanoid skeleton when nothing was remembered.
void ToggleDebugDrawing(runtime::RenderTuningStore& Tuning, DebugDrawFlags& Hidden);

// F3: the next mode in View > Visualization Mode order, back to the first after the last.
void CycleVisualizationMode(runtime::RenderTuningStore& Tuning);

// Unreal-style Alt+number keys for the common Visualization modes (Alt+2 Wireframe, Alt+3 Unlit, Alt+4 Lit, ...).
// Call once per ImGui frame, outside text input.
void HandleViewHotkeys(runtime::RenderTuningStore& Tuning);

// The Alt+number keys above as Shortcuts window rows (group "View").
void AppendViewShortcuts(std::vector<ShortcutInfo>& Out);

// Menu bar label of the active mode ("" for Lit), so a non-Lit viewport is never mistaken for the real image.
[[nodiscard]] const char* GetVisualizationModeBadge(const runtime::RenderTuningStore& Tuning);

}  // namespace plana::devtools
