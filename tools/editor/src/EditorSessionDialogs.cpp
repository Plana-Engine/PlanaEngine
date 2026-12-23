#include <algorithm>
#include <filesystem>
#include <format>
#include <functional>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "EditorSessionState.h"
#include "plana/agent/AssetImport.h"
#include "plana/core/AsciiText.h"
#include "plana/core/AssetPath.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/Platform.h"
#include "plana/runtime/ParticleEffectEdits.h"
#include "plana/world/Components.h"
#include "plana/world/SceneEditSet.h"

namespace plana::editor {

namespace {

[[nodiscard]] std::optional<agent::AssetImportKind> FindImportKind(const std::string& SourcePath) {
    return agent::FindAssetImportKind(platform::PathToUtf8(platform::Utf8ToPath(SourcePath).extension()));
}

// The entity's name as a file name: lower case, with '_' for everything but letters and digits.
[[nodiscard]] std::string MakeFileName(std::string_view Name) {
    std::string File = core::ToLowerAscii(Name);
    std::ranges::replace_if(
        File,
        [](char Letter) {
            return Letter >= 0 && (Letter < '0' || Letter > '9') && (Letter < 'a' || Letter > 'z');
        },
        '_'
    );
    return File.empty() ? "prefab" : File;
}

}  // namespace

void EditorSession::ImplState::OpenDialog(EditorDialog Kind) {
    Dialog = Kind;
    if (Kind == EditorDialog::LoadPath || Kind == EditorDialog::SavePath) {
        const std::string& LoadedPath = RuntimePtr->GetLoadedScenePath();
        DialogText = Kind == EditorDialog::LoadPath ? std::string()
            : LoadedPath.empty()                    ? std::format("{}://scenes/untitled.scene.json", GetNewFileMount())
                                                    : LoadedPath;
        DialogError.clear();
        Shell.EditText("dialog_field", DialogText);
    } else if (Kind == EditorDialog::Rename) {
        const auto* const Name =
            std::as_const(RuntimePtr->GetWorld()).TryGet<world::NameComponent>(Selection.GetActive());
        DialogText = Name != nullptr ? Name->Name : std::string();
        Shell.EditText("dialog_field", DialogText);
    } else if (Kind == EditorDialog::Import) {
        const std::optional<agent::AssetImportKind> ImportKind = FindImportKind(ImportQueue.front());
        DialogText =
            ImportKind.has_value() ? agent::MakeDefaultImportTarget(ImportQueue.front(), *ImportKind) : std::string();
        DialogError.clear();
        ImportConfirmed = false;
        Shell.EditText("dialog_field", DialogText);
    } else if (Kind == EditorDialog::MakePrefab) {
        const auto* const Name =
            std::as_const(RuntimePtr->GetWorld()).TryGet<world::NameComponent>(Selection.GetActive());
        DialogText = std::format(
            "{}://prefabs/{}{}",
            GetNewFileMount(),
            MakeFileName(Name != nullptr ? Name->Name : std::string()),
            core::PrefabFileSuffix
        );
        DialogError.clear();
        Shell.EditText("dialog_field", DialogText);
    } else if (Kind == EditorDialog::AddComponent || Kind == EditorDialog::SearchCommands) {
        DialogChoices = Kind == EditorDialog::SearchCommands ? ListCommandChoices()
            : EffectPath.empty()                             ? ListAddableComponents()
                                                             : ListEffectAdditions();
        DialogPicked = 0;
        DialogText.clear();
        Shell.EditText("dialog_field", DialogText);
    }
    // Shown this frame even when a shortcut opens it: a hidden field loses the typing.
    UpdateDialog();
}

std::string_view EditorSession::ImplState::GetNewFileMount() const {
    return RuntimePtr->GetVfs().ResolveMountedWritePath("game://scenes/").empty() ? "engine" : "game";
}

void EditorSession::ImplState::OpenForSelected(EditorDialog Kind) {
    if (RuntimePtr->GetWorld().IsAlive(Selection.GetActive()) ||
        (Kind == EditorDialog::AddComponent && !EffectPath.empty())) {
        OpenDialog(Kind);
    } else {
        StatusBanner = "Select an entity first";
    }
}

void EditorSession::ImplState::UpdateDialogChoices(EditorShellResource& State) {
    DialogMatches.clear();
    for (usize Index = 0; Index < DialogChoices.size(); ++Index) {
        if (MatchesSearch(DialogChoices[Index].Label, DialogText)) {
            DialogMatches.push_back(Index);
        }
    }
    DialogPicked = std::min(DialogPicked, DialogMatches.empty() ? 0u : DialogMatches.size() - 1u);
    for (usize Match = 0; Match < DialogMatches.size(); ++Match) {
        const DialogChoice& Choice = DialogChoices[DialogMatches[Match]];
        State.DialogChoices.push_back(
            EditorReportItem{
                .Label = Choice.Label,
                .Value = Choice.Detail,
                .Style = Match == DialogPicked ? "editor_selected" : "row",
            }
        );
    }
}

void EditorSession::ImplState::MoveDialogPick(const platform::InputFrame& Input) {
    if (Dialog != EditorDialog::AddComponent && Dialog != EditorDialog::SearchCommands) {
        return;
    }
    const bool Up = Input.WasKeyPressed(platform::KeyCode::Up);
    if (!Up && !Input.WasKeyPressed(platform::KeyCode::Down)) {
        return;
    }
    if (Up) {
        DialogPicked -= DialogPicked > 0u ? 1u : 0u;
    } else if (DialogPicked + 1u < DialogMatches.size()) {
        ++DialogPicked;
    }
    constexpr f32 RowPixels = 24.0f;
    const f32 Top = static_cast<f32>(DialogPicked) * RowPixels;
    Shell.ScrollIntoView("dialog_choices", Top, Top + RowPixels);
}

void EditorSession::ImplState::RunDialogChoice(usize Match) {
    if (Match >= DialogMatches.size()) {
        return;
    }
    // The choice may open a dialog of its own.
    const std::function<void()> Run = DialogChoices[DialogMatches[Match]].Run;
    Dialog = EditorDialog::None;
    DialogChoices.clear();
    DialogMatches.clear();
    Run();
}

void EditorSession::ImplState::MakePrefabOfSelected() {
    const world::World& World = RuntimePtr->GetWorld();
    if (!World.IsAlive(Selection.GetActive())) {
        return;
    }
    const core::Uuid Id = World.GetUuid(Selection.GetActive());
    const core::Json Params{{"uuid", Id.ToString()}, {"path", DialogText}};
    if (const core::Result<core::Json> Made = InvokeAsPerson("prefab_create", Params); !Made) {
        DialogError = Made.error().Message;
        Dialog = EditorDialog::MakePrefab;
        return;
    }
    Selection.Set(World.FindEntityByUuid(Id));
    StatusBanner = std::format("Made {}", DialogText);
    if (ContentBrowser != nullptr) {
        ContentBrowser->Refresh();
    }
}

void EditorSession::ImplState::AskAboutUnsaved(bool LeavesEditor, std::function<void()> Then) {
    if (RuntimePtr->GetSceneEdits().IsEmpty() && RuntimePtr->GetParticleEffectEdits().ListUnsaved().empty() &&
        (!LeavesEditor || DirtyTuningDomains.empty())) {
        Then();
        return;
    }
    AfterUnsaved = std::move(Then);
    DialogError.clear();
    OpenDialog(EditorDialog::Unsaved);
}

void EditorSession::ImplState::AskAboutLeftoverEdits() {
    if (std::exchange(ReturnsFromCrash, false)) {
        StatusBanner = "The Editor crashed and started again; AI Chat has the crash report";
        if (Commands->GetUnsavedEditsFile().GetLeftover().has_value()) {
            const std::string Crashed = std::move(StatusBanner);
            RecoverLeftoverEdits();
            StatusBanner = std::format("{}. {}", Crashed, StatusBanner);
        }
    }
    const bool Waiting = Commands->GetUnsavedEditsFile().GetLeftover().has_value();
    if (Waiting && Dialog == EditorDialog::None) {
        DialogError.clear();
        OpenDialog(EditorDialog::Recover);
    } else if (!Waiting && Dialog == EditorDialog::Recover) {
        Dialog = EditorDialog::None;  // an agent answered
    }
}

void EditorSession::ImplState::ListLeftover(EditorShellResource& State) const {
    const std::optional<agent::UnsavedEditsFile::Leftover>& Leftover = Commands->GetUnsavedEditsFile().GetLeftover();
    if (!Leftover.has_value()) {
        return;
    }
    const auto Line = [&State](std::string Text) {
        State.DialogLines.push_back(EditorReportItem{.Label = std::move(Text), .Style = "editor_body"});
    };
    Line("The Editor stopped before these changes were saved:");
    if (const usize Entities = Leftover->CountEntities(); Entities > 0u) {
        Line(
            std::format(
                "  {} entities in {}",
                Entities,
                Leftover->ScenePath.empty() ? std::string_view("a new scene") : std::string_view(Leftover->ScenePath)
            )
        );
    }
    for (const auto& [Name, Values] : Leftover->Tunings.Members()) {
        Line(std::format("  tuning {}", Name));
    }
    if (const usize Materials = Leftover->Materials.Size(); Materials > 0u) {
        Line(std::format("  {} material look(s)", Materials));
    }
    for (const auto& [Path, Values] : Leftover->ParticleEffects.Members()) {
        Line(std::format("  particle effect {}", Path));
    }
}

void EditorSession::ImplState::RecoverLeftoverEdits() {
    const core::Result<core::Json> Recovered = InvokeAsPerson("scene_recover");
    if (!Recovered) {
        DialogError = Recovered.error().Message;
        Dialog = EditorDialog::Recover;
        return;
    }
    ShowOpenedScene(RuntimePtr->GetLoadedScenePath());
    for (const core::Json& Name : (*Recovered)["tunings"].Elements()) {
        DirtyTuningDomains.insert(*Name.AsString());
    }
    StatusBanner = "Restored the unsaved changes; they are still unsaved";
    if (const usize Skipped = (*Recovered)["skipped_edit_entities"].Size(); Skipped > 0u) {
        StatusBanner += std::format("; {} entities are no longer in the scene file", Skipped);
    }
    for (const core::Json& Problem : (*Recovered)["problems"].Elements()) {
        StatusBanner += std::format("; {}", *Problem.AsString());
    }
}

void EditorSession::ImplState::ListUnsaved(EditorShellResource& State) const {
    constexpr usize ShownEntities = 6;
    const world::World& World = RuntimePtr->GetWorld();
    const auto& Edits = std::as_const(*RuntimePtr).GetSceneEdits().GetEntityEdits();
    const auto Line = [&State](std::string Text, std::string Style = "editor_body") {
        State.DialogLines.push_back(EditorReportItem{.Label = std::move(Text), .Style = std::move(Style)});
    };
    if (!Edits.empty()) {
        const std::string& Path = RuntimePtr->GetLoadedScenePath();
        const std::string_view Scene = Path.empty() ? std::string_view("The new scene") : Path;
        Line(std::format("{} has {} unsaved change(s):", Scene, Edits.size()));
    }
    for (const auto& [Id, Recorded] : Edits | std::views::take(ShownEntities)) {
        const auto* const Name = World.TryGet<world::NameComponent>(World.FindEntityByUuid(Id));
        std::string Label = Name != nullptr ? Name->Name : Recorded.Header.StringOr("name");
        Label = Label.empty() ? Id.ToString() : std::move(Label);
        Line(std::format("  {}{}", Label, Recorded.Spawned ? " (new)" : Recorded.Destroyed ? " (deleted)" : ""));
    }
    if (Edits.size() > ShownEntities) {
        Line(std::format("  and {} more", Edits.size() - ShownEntities), "editor_muted");
    }
    for (const std::string& Path : RuntimePtr->GetParticleEffectEdits().ListUnsaved()) {
        Line(std::format("The particle effect {} has unsaved changes.", Path));
    }
    if (!DirtyTuningDomains.empty()) {
        Line(std::format("{} tuning file(s) have unsaved changes.", DirtyTuningDomains.size()));
    }
}

// Cleared before it runs, since it may open this dialog again with another step to run.
void EditorSession::ImplState::RunAfterUnsaved() {
    const std::function<void()> Next = std::move(AfterUnsaved);
    AfterUnsaved = nullptr;
    Next();
}

void EditorSession::ImplState::SaveUnsavedAndGoOn() {
    if (RuntimePtr->GetLoadedScenePath().empty() && !RuntimePtr->GetSceneEdits().IsEmpty()) {
        OpenDialog(EditorDialog::SavePath);
        return;
    }
    SaveSceneAndModifiedTuning();
    GoOnIfAllSaved();
}

void EditorSession::ImplState::GoOnIfAllSaved() {
    if (!RuntimePtr->GetSceneEdits().IsEmpty() || !RuntimePtr->GetParticleEffectEdits().ListUnsaved().empty() ||
        !DirtyTuningDomains.empty()) {
        DialogError = StatusBanner;
        Dialog = EditorDialog::Unsaved;
        return;
    }
    RunAfterUnsaved();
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
            DialogError = Imported.error().Message;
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
    State.DialogChoices.clear();
    State.DialogShowChoices = false;
    State.DialogHint = "editor.dialog.path_hint";
    State.DialogShowField = false;
    State.DialogShowConfirm = true;
    State.DialogConfirmDisabled = false;
    State.DialogShowDiscard = Dialog == EditorDialog::Unsaved || Dialog == EditorDialog::Recover;
    State.DialogDiscard = Dialog == EditorDialog::Recover ? "editor.dialog.discard_kept" : "editor.dialog.discard";
    State.DialogShowCancel = Dialog != EditorDialog::Recover;
    const auto Line = [&State](std::string Text, std::string Style = "editor_body") {
        State.DialogLines.push_back(EditorReportItem{.Label = std::move(Text), .Style = std::move(Style)});
    };
    switch (Dialog) {
        case EditorDialog::None:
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
            State.DialogConfirm = "OK";
            break;
        }
        case EditorDialog::LoadPath:
        case EditorDialog::SavePath: {
            const bool Saving = Dialog == EditorDialog::SavePath;
            State.DialogTitle = "Scene path";
            Line(Saving ? "Save the scene to:" : "Load the scene at:");
            State.DialogShowField = true;
            if (!DialogError.empty()) {
                Line(DialogError, "editor_error");
            }
            State.DialogConfirm = Saving ? "Save" : "Load";
            State.DialogConfirmDisabled = DialogText.empty();
            break;
        }
        case EditorDialog::AddComponent:
        case EditorDialog::SearchCommands:
            State.DialogTitle = Dialog == EditorDialog::SearchCommands ? "Search commands"
                : EffectPath.empty()                                   ? "Add component"
                : SelectedEmitter.empty()                              ? std::string("Add to the effect")
                                                                       : std::format("Add to {}", SelectedEmitter);
            State.DialogShowField = true;
            State.DialogHint = "editor.dialog.search_hint";
            State.DialogShowChoices = true;
            UpdateDialogChoices(State);
            State.DialogConfirm = Dialog == EditorDialog::AddComponent ? "Add" : "Run";
            State.DialogConfirmDisabled = DialogMatches.empty();
            break;
        case EditorDialog::Unsaved:
            State.DialogTitle = "Save changes?";
            ListUnsaved(State);
            if (!DialogError.empty()) {
                Line(DialogError, "editor_error");
            }
            State.DialogConfirm = "Save";
            break;
        case EditorDialog::Recover:
            State.DialogTitle = "Restore unsaved changes?";
            ListLeftover(State);
            if (!DialogError.empty()) {
                Line(DialogError, "editor_error");
            }
            State.DialogConfirm = "Restore";
            break;
        case EditorDialog::MakePrefab:
            State.DialogTitle = "Make prefab";
            Line("Save the entity and everything under it as:");
            State.DialogShowField = true;
            Line("It becomes an instance of the new prefab.", "editor_muted");
            if (!DialogError.empty()) {
                Line(DialogError, "editor_error");
            }
            State.DialogConfirm = "Make";
            State.DialogConfirmDisabled = DialogText.empty();
            break;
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
                } else if (!DialogError.empty()) {
                    Line(DialogError, "editor_error");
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
            DialogError.clear();
            break;
        case EditorDialog::Handoff:
            AskAboutUnsaved(true, [this] {
                ShowFailure(RequestSceneHandoff(HandoffCandidateScene, HandoffCandidateModule));
            });
            break;
        case EditorDialog::Unsaved:
            SaveUnsavedAndGoOn();
            break;
        case EditorDialog::Recover:
            RecoverLeftoverEdits();
            break;
        case EditorDialog::AddComponent:
        case EditorDialog::SearchCommands:
            RunDialogChoice(DialogPicked);
            break;
        case EditorDialog::MakePrefab:
            MakePrefabOfSelected();
            break;
        case EditorDialog::SavePath:
            if (const core::Result<void> Saved = SaveSceneAs(DialogText); !Saved) {
                DialogError = Saved.error().Message;
                Dialog = EditorDialog::SavePath;
            } else if (AfterUnsaved != nullptr) {
                GoOnIfAllSaved();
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
                    RuntimePtr->GetWorld().GetUuid(Selection.GetActive()),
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
            Dialog == EditorDialog::Rename || Dialog == EditorDialog::Import || Dialog == EditorDialog::MakePrefab;
        const bool CanImport =
            Dialog != EditorDialog::Import || (!ImportConfirmed && FindImportKind(ImportQueue.front()).has_value());
        if ((Dialog == EditorDialog::AddComponent || Dialog == EditorDialog::SearchCommands) && DialogMatches.empty()) {
            return;
        }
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
        // The kept changes need an answer: no edit is kept while they wait.
        if (!ImportConfirmed && Dialog != EditorDialog::Recover) {
            Dialog = EditorDialog::None;
            AfterUnsaved = nullptr;
        }
    } else if (Action.Action == "editor.dialog_field"_id) {
        if (DialogText != Action.Text) {
            DialogPicked = 0;
        }
        DialogText = Action.Text;
        if (Action.Input == ui::TextInputSubmitted) {
            ConfirmIfAllowed();
        }
    } else if (Action.Action == "editor.dialog_choice"_id && Action.Item.has_value()) {
        RunDialogChoice(*Action.Item);
    } else if (Action.Action == "editor.dialog_discard"_id && Dialog == EditorDialog::Unsaved) {
        Dialog = EditorDialog::None;
        for (const std::string& Path : RuntimePtr->GetParticleEffectEdits().ListUnsaved()) {
            RunAsPerson("particle_reset", {{"path", Path}});
        }
        RunAfterUnsaved();
    } else if (Action.Action == "editor.dialog_discard"_id && Dialog == EditorDialog::Recover) {
        Dialog = EditorDialog::None;
        RunAsPerson("scene_recover", {{"discard", true}});
    } else if (Action.Action == "editor.dialog_confirm"_id) {
        ConfirmIfAllowed();
    }
}

}  // namespace plana::editor
