#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <utility>

#include "EditorSessionState.h"
#include "plana/agent/AssetImport.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/Platform.h"
#include "plana/world/Components.h"

namespace plana::editor {

namespace {

[[nodiscard]] std::optional<agent::AssetImportKind> FindImportKind(const std::string& SourcePath) {
    return agent::FindAssetImportKind(platform::PathToUtf8(platform::Utf8ToPath(SourcePath).extension()));
}

}  // namespace

void EditorSession::ImplState::OpenDialog(EditorDialog Kind) {
    Dialog = Kind;
    if (Kind == EditorDialog::LoadPath || Kind == EditorDialog::SavePath) {
        DialogText = Kind == EditorDialog::SavePath ? std::string(ScenePathBuffer.data()) : std::string();
        Shell.EditText("dialog_field", DialogText);
    } else if (Kind == EditorDialog::Rename) {
        const auto* const Name = std::as_const(RuntimePtr->GetWorld()).TryGet<world::NameComponent>(SelectedEntity);
        DialogText = Name != nullptr ? Name->Name : std::string();
        Shell.EditText("dialog_field", DialogText);
    } else if (Kind == EditorDialog::Import) {
        const std::optional<agent::AssetImportKind> ImportKind = FindImportKind(ImportQueue.front());
        DialogText =
            ImportKind.has_value() ? agent::MakeDefaultImportTarget(ImportQueue.front(), *ImportKind) : std::string();
        ImportError.clear();
        ImportConfirmed = false;
        Shell.EditText("dialog_field", DialogText);
    }
}

void EditorSession::ImplState::PickFilesToImport() {
    if (!RuntimePtr->GetPlatform()
             .ShowOpenFileDialog("Models, images and sounds", agent::ListAssetImportExtensions())) {
        StatusBanner = "Import needs the Editor's window";
    }
}

void EditorSession::ImplState::UpdateImports() {
    for (std::string& File : RuntimePtr->GetPlatform().TakeOpenedFiles()) {
        ImportQueue.push_back(std::move(File));
    }
    if (Dialog == EditorDialog::Import && ImportConfirmed && !ImportQueue.empty()) {
        // The dialog said "Importing" last frame; the cook runs now, while the Editor waits.
        ImportConfirmed = false;
        const std::string Source = ImportQueue.front();
        const core::Result<core::Json> Imported = Commands->Invoke(
            "asset_import",
            {{"source_path", Source}, {"target", DialogText}},
            agent::EditSource::Human()
        );
        if (!Imported) {
            ImportError = Imported.error().Message;
            return;
        }
        const core::Json* const Prefab = Imported->Find("prefab");
        const std::string* const PrefabText = Prefab != nullptr ? Prefab->AsString() : nullptr;
        StatusBanner = PrefabText != nullptr
            ? std::format("Imported {}: drag {} from the Content Browser", DialogText, *PrefabText)
            : std::format("Imported {}", DialogText);
        ImportQueue.pop_front();
        Dialog = EditorDialog::None;
        if (ContentBrowser != nullptr) {
            ContentBrowser->Refresh();
        }
    }
    if (Dialog == EditorDialog::None && !ImportQueue.empty()) {
        OpenDialog(EditorDialog::Import);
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
            State.DialogConfirmDisabled = DialogText.empty();
            break;
        }
        case EditorDialog::Rename:
            State.DialogTitle = "Rename entity";
            Line("New name:");
            State.DialogShowField = true;
            State.DialogConfirm = "Rename";
            State.DialogConfirmDisabled = DialogText.empty();
            break;
        case EditorDialog::Import: {
            const std::string& Source = ImportQueue.front();
            State.DialogTitle = "Import asset";
            Line(platform::PathToUtf8(platform::Utf8ToPath(Source).filename()));
            const std::optional<agent::AssetImportKind> Kind = FindImportKind(Source);
            if (!Kind.has_value()) {
                Line(
                    agent::ExplainRefusedImport(platform::PathToUtf8(platform::Utf8ToPath(Source).extension())),
                    "editor_error"
                );
                State.DialogShowConfirm = false;
            } else {
                Line(
                    std::format(
                        "Import this {} to (game://<folder>/<name>, no extension):",
                        agent::AssetImportKindName(*Kind)
                    )
                );
                State.DialogShowField = true;
                if (*Kind == agent::AssetImportKind::Model) {
                    Line("It also gets a prefab in game://prefabs/ to drag from the Content Browser.", "editor_muted");
                }
                if (ImportConfirmed) {
                    Line("Importing...", "editor_question");
                } else if (!ImportError.empty()) {
                    Line(ImportError, "editor_error");
                }
                State.DialogConfirm = "Import";
                State.DialogConfirmDisabled = DialogText.empty() || ImportConfirmed;
            }
            if (ImportQueue.size() > 1u) {
                Line(std::format("{} more file(s) after this one.", ImportQueue.size() - 1u), "editor_muted");
            }
            break;
        }
    }
}

void EditorSession::ImplState::ConfirmDialog() {
    const EditorDialog Confirmed = std::exchange(Dialog, EditorDialog::None);
    switch (Confirmed) {
        case EditorDialog::None:
            break;
        case EditorDialog::Import:
            // Stays open as "Importing" for one frame so the person sees it before the cook holds the Editor.
            Dialog = EditorDialog::Import;
            ImportConfirmed = true;
            ImportError.clear();
            break;
        case EditorDialog::Stop:
            ReopenSceneStopped();
            break;
        case EditorDialog::Handoff:
            (void)RequestSceneHandoff(HandoffCandidateScene, HandoffCandidateModule);
            break;
        case EditorDialog::SavePath:
            if (!DialogText.empty()) {
                SetScenePathText(DialogText);
                (void)SaveSceneAndModifiedTuning();
            }
            break;
        case EditorDialog::LoadPath:
            if (!DialogText.empty()) {
                PickSceneFromMenu(DialogText);
            }
            break;
        case EditorDialog::Rename:
            if (!DialogText.empty()) {
                EditComponent(
                    RuntimePtr->GetWorld().GetUuid(SelectedEntity),
                    world::NameComponent::DescribeType().Name,
                    {{"name", DialogText}}
                );
            }
            break;
    }
}

void EditorSession::ImplState::RunDialogAction(const ui::UiRequestedAction& Action) {
    if (Dialog == EditorDialog::None) {
        return;
    }
    const auto ConfirmIfAllowed = [this] {
        const bool NeedsText = Dialog == EditorDialog::LoadPath || Dialog == EditorDialog::SavePath ||
            Dialog == EditorDialog::Rename || Dialog == EditorDialog::Import;
        const bool CanImport =
            Dialog != EditorDialog::Import || (!ImportConfirmed && FindImportKind(ImportQueue.front()).has_value());
        const bool CanConfirm = Dialog == EditorDialog::Handoff
            ? FindHandoffExecutable(HandoffCandidateModule).has_value()
            : !(NeedsText && DialogText.empty()) && CanImport;
        if (CanConfirm) {
            ConfirmDialog();
        }
    };
    if (Action.Action == "editor.dialog_cancel"_id) {
        // A confirmed import runs next frame; it cannot be cancelled any more.
        if (Dialog == EditorDialog::Import && !ImportConfirmed) {
            ImportQueue.pop_front();
        }
        if (!ImportConfirmed) {
            Dialog = EditorDialog::None;
        }
    } else if (Action.Action == "editor.dialog_field"_id) {
        DialogText = Action.Text;
        // Enter in the field confirms; leaving it (Input 2) or typing (Input 0) does not.
        if (Action.Input == 1.0f) {
            ConfirmIfAllowed();
        }
    } else if (Action.Action == "editor.dialog_confirm"_id) {
        ConfirmIfAllowed();
    }
}

}  // namespace plana::editor
