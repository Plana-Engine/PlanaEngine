#include <filesystem>
#include <format>
#include <string>
#include <utility>

#include "EditorSessionState.h"

namespace plana::editor {

void EditorSession::ImplState::OpenDialog(EditorDialog Kind) {
    Dialog = Kind;
    if (Kind == EditorDialog::LoadPath || Kind == EditorDialog::SavePath) {
        DialogPath = Kind == EditorDialog::SavePath ? std::string(ScenePathBuffer.data()) : std::string();
        Shell.EditText("dialog_field", DialogPath);
    }
}

void EditorSession::ImplState::UpdateDialog() {
    EditorShellResource& State = Shell.GetResource();
    State.DialogShown = Dialog != EditorDialog::None;
    State.DialogLines.clear();
    State.DialogShowField = false;
    State.DialogShowConfirm = true;
    State.DialogConfirmDisabled = false;
    const auto Line = [&State](std::string Text, std::string Style = "editor_body") {
        State.DialogLines.push_back(EditorReportItem{.Label = std::move(Text), .Style = std::move(Style)});
    };
    switch (Dialog) {
        case EditorDialog::None:
            break;
        case EditorDialog::Stop:
            State.DialogTitle = "Stop and reopen the scene";
            Line(std::format("Stop reopens '{}' from its file.", RuntimePtr->GetLoadedScenePath()));
            Line(
                std::format(
                    "Unsaved scene edits are lost (Cancel, then {} to keep them).",
                    ShortcutLabel(ShortcutCommand::SaveScene)
                ),
                "editor_question"
            );
            State.DialogConfirm = "Stop";
            break;
        case EditorDialog::Handoff: {
            State.DialogTitle = "Open scene in its game";
            Line(std::format("'{}'", HandoffCandidateScene));
            Line(
                std::format("needs game module '{}', which this executable does not provide.", HandoffCandidateModule)
            );
            const core::Result<std::filesystem::path> ExePath = FindHandoffExecutable(HandoffCandidateModule);
            State.DialogShowConfirm = ExePath.has_value();
            if (!ExePath) {
                Line(std::format("Cannot reopen: {}", ExePath.error().Message), "editor_error");
                break;
            }
            Line(std::format("Editor will close and reopen in {} on this scene.", ExePath->filename().string()));
            if (!DirtyTuningDomains.empty()) {
                Line(
                    std::format(
                        "{} tuning domain(s) have unsaved changes (Cancel, then {} to keep them).",
                        DirtyTuningDomains.size(),
                        ShortcutLabel(ShortcutCommand::SaveScene)
                    ),
                    "editor_question"
                );
            }
            Line("Unsaved scene edits are not carried over.", "editor_muted");
            State.DialogConfirm = "OK";
            break;
        }
        case EditorDialog::LoadPath:
        case EditorDialog::SavePath: {
            const bool Saving = Dialog == EditorDialog::SavePath;
            State.DialogTitle = "Scene path";
            Line(Saving ? "Save the scene to:" : "Load the scene at:");
            State.DialogShowField = true;
            State.DialogConfirm = Saving ? "Save" : "Load";
            State.DialogConfirmDisabled = DialogPath.empty();
            break;
        }
    }
}

void EditorSession::ImplState::ConfirmDialog() {
    const EditorDialog Confirmed = std::exchange(Dialog, EditorDialog::None);
    switch (Confirmed) {
        case EditorDialog::None:
            break;
        case EditorDialog::Stop:
            ReopenSceneStopped();
            break;
        case EditorDialog::Handoff:
            (void)RequestSceneHandoff(HandoffCandidateScene, HandoffCandidateModule);
            break;
        case EditorDialog::SavePath:
            if (!DialogPath.empty()) {
                SetScenePathText(DialogPath);
                (void)SaveSceneAndModifiedTuning();
            }
            break;
        case EditorDialog::LoadPath:
            if (!DialogPath.empty()) {
                PickSceneFromMenu(DialogPath);
            }
            break;
    }
}

void EditorSession::ImplState::RunDialogAction(const ui::UiRequestedAction& Action) {
    if (Dialog == EditorDialog::None) {
        return;
    }
    if (Action.Action == "editor.dialog_cancel"_id) {
        Dialog = EditorDialog::None;
    } else if (Action.Action == "editor.dialog_field"_id) {
        DialogPath = Action.Text;
        // Enter in the field confirms; leaving it (Input 2) or typing (Input 0) does not.
        if (Action.Input == 1.0f) {
            ConfirmDialog();
        }
    } else if (Action.Action == "editor.dialog_confirm"_id) {
        const bool NeedsPath = Dialog == EditorDialog::LoadPath || Dialog == EditorDialog::SavePath;
        const bool CanConfirm = Dialog == EditorDialog::Handoff
            ? FindHandoffExecutable(HandoffCandidateModule).has_value()
            : !(NeedsPath && DialogPath.empty());
        if (CanConfirm) {
            ConfirmDialog();
        }
    }
}

}  // namespace plana::editor
