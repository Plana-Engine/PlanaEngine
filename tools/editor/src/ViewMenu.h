#pragma once

#include <vector>

#include "EditorKeymap.h"
#include "EditorShell.h"
#include "Shortcuts.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/world/DebugDrawBuffer.h"

namespace plana::editor {

// View > Visualization Mode and View > Show of the Editor shell.
[[nodiscard]] std::vector<ShellMenuRow> ListVisualizationRows(
    agent::EditorCommandRegistry& Commands,
    const EditorKeymap& Keys
);
[[nodiscard]] std::vector<ShellMenuRow> ListShowRows(agent::EditorCommandRegistry& Commands);

// What the Editor shows from its start; not an edit a person made, so undo does not know it.
void ShowEditorGuides(runtime::Runtime& Engine, bool PlayerStarts, bool Cameras);

void ToggleDebugDrawing(agent::EditorCommandRegistry& Commands, world::DebugDrawParams& Hidden);

void CycleVisualizationMode(agent::EditorCommandRegistry& Commands);

// Shows the visualization mode whose key Command is (ShortcutCommand::ViewLit, ...); other commands do nothing.
void RunVisualizationShortcut(agent::EditorCommandRegistry& Commands, ShortcutCommand Command);

[[nodiscard]] const char* GetVisualizationModeBadge(const runtime::Runtime& Engine);

}  // namespace plana::editor
