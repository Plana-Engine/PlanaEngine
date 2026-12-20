#pragma once

#include <vector>

#include "EditorShell.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/editor/EditorApp.h"
#include "plana/platform/InputFrame.h"
#include "plana/world/DebugDrawBuffer.h"

namespace plana::editor {

// View > Visualization Mode and View > Show of the Editor shell.
[[nodiscard]] std::vector<ShellMenuRow> ListVisualizationRows(agent::EditorCommandRegistry& Commands);
[[nodiscard]] std::vector<ShellMenuRow> ListShowRows(agent::EditorCommandRegistry& Commands);

// What the Editor shows from its start; not an edit a person made, so undo does not know it.
void ShowDefaultEditorGuides(runtime::Runtime& Engine);

void ToggleDebugDrawing(agent::EditorCommandRegistry& Commands, world::DebugDrawParams& Hidden);

void CycleVisualizationMode(agent::EditorCommandRegistry& Commands);

// Unreal-style Alt+number keys for the common Visualization modes (Alt+2 Wireframe, Alt+3 Unlit, Alt+4 Lit, ...).
// Call once per frame, outside text input.
void HandleViewHotkeys(agent::EditorCommandRegistry& Commands, const platform::InputFrame& Input);

void AppendViewShortcuts(std::vector<ShortcutInfo>& Out);

[[nodiscard]] const char* GetVisualizationModeBadge(const runtime::Runtime& Engine);

}  // namespace plana::editor
