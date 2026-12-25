#pragma once

// What the parts of the Editor share: the engine, the shell, the selection, and the edits a person makes. A panel keeps
// everything only it uses in its own class.

#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include "EditorPreferences.h"
#include "EditorShell.h"
#include "EntitySelection.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/runtime/Runtime.h"

namespace plana::editor {

// The window open over the panels.
enum class EditorWindow : u8 { None, Preferences, ProjectSettings, Help };

struct EditorContext {
    // The commands agents also run, and their Runtime; set while the session is initialized.
    agent::EditorCommandRegistry* Commands = nullptr;
    runtime::Runtime* RuntimePtr = nullptr;
    EditorShell Shell;
    EntitySelection Selection;
    // The person's settings, read and saved by PreferencesPanel.
    EditorPreferences Preferences;
    EditorWindow OpenWindow = EditorWindow::None;
    std::string StatusBanner;
    std::unordered_set<std::string> DirtyTuningDomains;

    // Runs a command of the registry as the person, the same one agents call; the status bar says why it failed.
    [[nodiscard]] core::Result<core::Json> InvokeAsPerson(
        std::string_view CommandName,
        const core::Json& Params = core::Json::MakeObject()
    );
    // The same for a caller that needs no answer.
    void RunAsPerson(std::string_view CommandName, const core::Json& Params);
    // Sends the fields the person changed in a component's rows through entity_patch, the edit command agents use, so
    // the edit is checked, saved and followed by physics the same way (AGENTS.md rule `shared-editor-commands`).
    void EditComponent(const core::Uuid& Entity, const std::string& ComponentName, core::Json Changed);
    void EditTuning(const std::string& Name, const std::vector<std::string>& Path, core::Json Value);
    void SaveTuning(std::string_view Name);
};

}  // namespace plana::editor
