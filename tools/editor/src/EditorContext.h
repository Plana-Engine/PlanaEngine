#pragma once

// What the parts of the Editor share: the engine, the shell, the selection, and the edits a person makes. A panel keeps
// everything only it uses in its own class.

#include <functional>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "EditorPreferences.h"
#include "EditorShell.h"
#include "EntitySelection.h"
#include "Shortcuts.h"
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
    // The one line of the status bar; an error stands out from what went well.
    void ShowStatus(std::string Text);
    void ShowError(std::string Text);
    void AddStatus(std::string_view Text) {
        Status += Text;
    }
    [[nodiscard]] const std::string& GetStatus() const noexcept {
        return Status;
    }
    [[nodiscard]] bool IsStatusError() const noexcept {
        return StatusIsError;
    }

    // The text of a string key in the shown language, with its {arguments} filled in.
    [[nodiscard]] std::string Translate(
        std::string_view Key,
        std::initializer_list<std::pair<std::string_view, core::Json>> Args = {}
    ) const;
    // The key that runs Command, for a sentence.
    [[nodiscard]] std::string DescribeKey(ShortcutCommand Command) const;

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
    // Says so when a system put the values of EditComponent back: a camera rig places its camera, a cutscene its
    // actors. Called once a frame, before that frame's edits.
    void ReportReturnedEdit();
    // The status text for an answer of scene_save.
    [[nodiscard]] std::string DescribeSaved(std::string_view Name, const core::Json& Saved) const;
    // What an answer of edit_undo or edit_redo says was taken back, and that it was the AI's.
    [[nodiscard]] std::string DescribeTakenBack(const core::Json& Answer) const;
    // Runs Edits as one undo step, or as part of the pointer drag's while one goes on.
    void RunAsOneStep(const std::function<void()>& Edits);
    void EditTuning(const std::string& Name, const std::vector<std::string>& Path, core::Json Value);
    void SaveTuning(std::string_view Name);
    void DiscardTuningEdits(std::string_view Name);

private:
    [[nodiscard]] core::Json ReadComponent(const core::Uuid& Entity, const std::string& ComponentName) const;

    struct ComponentEdit {
        core::Uuid Entity;
        std::string Component;
        core::Json Before;
        core::Json After;
    };
    std::vector<ComponentEdit> NewEdits;
    std::string Status;
    bool StatusIsError = false;
};

[[nodiscard]] std::vector<core::Uuid> ReadUuids(const core::Json& Texts);

}  // namespace plana::editor
