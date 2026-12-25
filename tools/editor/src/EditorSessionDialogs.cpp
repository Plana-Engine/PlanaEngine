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
#include "EntityRows.h"
#include "plana/agent/AssetImport.h"
#include "plana/core/AsciiText.h"
#include "plana/core/AssetPath.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/Platform.h"
#include "plana/world/Components.h"
#include "plana/world/PrefabAuthoring.h"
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
            return Letter >= 0 && !core::IsAsciiLetterOrDigit(Letter);
        },
        '_'
    );
    return File.empty() ? "prefab" : File;
}

}  // namespace

void EditorSession::ImplState::OpenDialog(EditorDialog Kind) {
    Dialog.Kind = Kind;
    if (Kind == EditorDialog::LoadPath || Kind == EditorDialog::SavePath) {
        const std::string& LoadedPath = Editor.RuntimePtr->GetLoadedScenePath();
        Dialog.Text = Kind == EditorDialog::LoadPath ? std::string()
            : LoadedPath.empty()                     ? std::format("{}://scenes/untitled.scene.json", GetNewFileMount())
                                                     : LoadedPath;
        Dialog.Error.clear();
        Dialog.EditText();
    } else if (Kind == EditorDialog::Rename) {
        const auto* const Name =
            std::as_const(Editor.RuntimePtr->GetWorld()).TryGet<world::NameComponent>(Editor.Selection.GetActive());
        Dialog.Text = Name != nullptr ? Name->Name : std::string();
        Dialog.EditText();
    } else if (Kind == EditorDialog::Import) {
        const std::optional<agent::AssetImportKind> ImportKind = FindImportKind(ImportQueue.front());
        Dialog.Text =
            ImportKind.has_value() ? agent::MakeDefaultImportTarget(ImportQueue.front(), *ImportKind) : std::string();
        Dialog.Error.clear();
        ImportConfirmed = false;
        Dialog.EditText();
    } else if (Kind == EditorDialog::MakePrefab) {
        const auto* const Name =
            std::as_const(Editor.RuntimePtr->GetWorld()).TryGet<world::NameComponent>(Editor.Selection.GetActive());
        Dialog.Text = std::format(
            "{}://prefabs/{}{}",
            GetNewFileMount(),
            MakeFileName(Name != nullptr ? Name->Name : std::string()),
            core::PrefabFileSuffix
        );
        Dialog.Error.clear();
        Dialog.EditText();
    } else if (Kind == EditorDialog::MakePrefabVariant) {
        std::string_view Name = FileName(VariantBase);
        Name.remove_suffix(core::PrefabFileSuffix.size());
        Dialog.Text = std::format("{}://prefabs/{}_variant{}", GetNewFileMount(), Name, core::PrefabFileSuffix);
        Dialog.Error.clear();
        Dialog.EditText();
    } else if (Kind == EditorDialog::AddComponent || Kind == EditorDialog::SearchCommands) {
        Dialog.SetChoices(
            Kind == EditorDialog::SearchCommands ? ListCommandChoices()
                : Effect.Path.empty()            ? Details.ListAddableComponents()
                                                 : ListEffectAdditions()
        );
    }
    // Shown this frame even when a shortcut opens it: a hidden field loses the typing.
    UpdateDialog();
}

std::string_view EditorSession::ImplState::GetNewFileMount() const {
    return Editor.RuntimePtr->GetVfs().ResolveMountedWritePath("game://scenes/").empty() ? "engine" : "game";
}

void EditorSession::ImplState::OpenForSelected(EditorDialog Kind) {
    if (Editor.RuntimePtr->GetWorld().IsAlive(Editor.Selection.GetActive()) ||
        (Kind == EditorDialog::AddComponent && !Effect.Path.empty())) {
        OpenDialog(Kind);
    } else {
        Editor.StatusBanner = "Select an entity first";
    }
}

void EditorSession::ImplState::MakePrefabOfSelected() {
    const world::World& World = Editor.RuntimePtr->GetWorld();
    if (!World.IsAlive(Editor.Selection.GetActive())) {
        return;
    }
    const core::Uuid Id = World.GetUuid(Editor.Selection.GetActive());
    const core::Json Params{{"uuid", Id.ToString()}, {"path", Dialog.Text}};
    if (const core::Result<core::Json> Made = Editor.InvokeAsPerson("prefab_create", Params); !Made) {
        Dialog.Error = Made.error().Message;
        Dialog.Kind = EditorDialog::MakePrefab;
        return;
    }
    Editor.Selection.Set(World.FindEntityByUuid(Id));
    Editor.StatusBanner = std::format("Made {}", Dialog.Text);
    if (ContentBrowser != nullptr) {
        ContentBrowser->Refresh();
    }
}

std::string EditorSession::ImplState::FindVariantBase() const {
    const runtime::Runtime& Engine = *Editor.RuntimePtr;
    if (const auto Instance = world::FindPrefabInstanceOf(Engine.GetWorld(), Editor.Selection.GetActive())) {
        return Instance->Prefab.GetPath();
    }
    return Engine.FindOpenPrefabRoot().IsValid() ? Engine.GetLoadedScenePath() : std::string();
}

void EditorSession::ImplState::OpenVariantDialog() {
    VariantBase = FindVariantBase();
    if (VariantBase.empty()) {
        Editor.StatusBanner = "Select a prefab instance first";
        return;
    }
    OpenDialog(EditorDialog::MakePrefabVariant);
}

void EditorSession::ImplState::MakePrefabVariant() {
    const core::Json Params{{"base", VariantBase}, {"path", Dialog.Text}};
    if (const core::Result<core::Json> Made = Editor.InvokeAsPerson("prefab_create_variant", Params); !Made) {
        Dialog.Error = Made.error().Message;
        Dialog.Kind = EditorDialog::MakePrefabVariant;
        return;
    }
    Editor.StatusBanner = std::format("Made {}", Dialog.Text);
    if (ContentBrowser != nullptr) {
        ContentBrowser->Refresh();
        ContentBrowser->OpenFileWindow(Dialog.Text);
    }
}

void EditorSession::ImplState::AskAboutUnsaved(bool LeavesEditor, std::function<void()> Then) {
    if (Editor.RuntimePtr->GetSceneEdits().IsEmpty() && Editor.RuntimePtr->ListUnsavedParticleEffects().empty() &&
        (!LeavesEditor || Editor.DirtyTuningDomains.empty())) {
        Then();
        return;
    }
    AfterUnsaved = std::move(Then);
    Dialog.Error.clear();
    OpenDialog(EditorDialog::Unsaved);
}

void EditorSession::ImplState::AskAboutLeftoverEdits() {
    if (std::exchange(ReturnsFromCrash, false)) {
        Editor.StatusBanner = "The Editor crashed and started again; AI Chat has the crash report";
        if (Editor.Commands->GetUnsavedEditsFile().GetLeftover().has_value()) {
            const std::string Crashed = std::move(Editor.StatusBanner);
            RecoverLeftoverEdits();
            Editor.StatusBanner = std::format("{}. {}", Crashed, Editor.StatusBanner);
        }
    }
    const bool Waiting = Editor.Commands->GetUnsavedEditsFile().GetLeftover().has_value();
    if (Waiting && !Dialog.IsOpen()) {
        Dialog.Error.clear();
        OpenDialog(EditorDialog::Recover);
    } else if (!Waiting && Dialog.Kind == EditorDialog::Recover) {
        Dialog.Kind = EditorDialog::None;  // an agent answered
    }
}

void EditorSession::ImplState::ListLeftover(EditorDialogResource& State) const {
    const std::optional<agent::UnsavedEditsFile::Leftover>& Leftover =
        Editor.Commands->GetUnsavedEditsFile().GetLeftover();
    if (!Leftover.has_value()) {
        return;
    }
    const auto Line = [&State](std::string Text) {
        State.Lines.push_back(EditorReportItem{.Label = std::move(Text), .Style = "editor_body"});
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
    const core::Result<core::Json> Recovered = Editor.InvokeAsPerson("scene_recover");
    if (!Recovered) {
        Dialog.Error = Recovered.error().Message;
        Dialog.Kind = EditorDialog::Recover;
        return;
    }
    ShowOpenedScene(Editor.RuntimePtr->GetLoadedScenePath());
    for (const core::Json& Name : (*Recovered)["tunings"].Elements()) {
        Editor.DirtyTuningDomains.insert(*Name.AsString());
    }
    Editor.StatusBanner = "Restored the unsaved changes; they are still unsaved";
    if (const usize Skipped = (*Recovered)["skipped_edit_entities"].Size(); Skipped > 0u) {
        Editor.StatusBanner += std::format("; {} entities are no longer in the scene file", Skipped);
    }
    for (const core::Json& Problem : (*Recovered)["problems"].Elements()) {
        Editor.StatusBanner += std::format("; {}", *Problem.AsString());
    }
}

void EditorSession::ImplState::ListUnsaved(EditorDialogResource& State) const {
    constexpr usize ShownEntities = 6;
    const world::World& World = Editor.RuntimePtr->GetWorld();
    const auto& Edits = std::as_const(*Editor.RuntimePtr).GetSceneEdits().GetEntityEdits();
    const auto Line = [&State](std::string Text, std::string Style = "editor_body") {
        State.Lines.push_back(EditorReportItem{.Label = std::move(Text), .Style = std::move(Style)});
    };
    if (!Edits.empty()) {
        const std::string& Path = Editor.RuntimePtr->GetLoadedScenePath();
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
    for (const std::string& Path : Editor.RuntimePtr->ListUnsavedParticleEffects()) {
        Line(std::format("The particle effect {} has unsaved changes.", Path));
    }
    if (!Editor.DirtyTuningDomains.empty()) {
        Line(std::format("{} tuning file(s) have unsaved changes.", Editor.DirtyTuningDomains.size()));
    }
}

// Cleared before it runs, since it may open this dialog again with another step to run.
void EditorSession::ImplState::RunAfterUnsaved() {
    const std::function<void()> Next = std::move(AfterUnsaved);
    AfterUnsaved = nullptr;
    Next();
}

void EditorSession::ImplState::SaveUnsavedAndGoOn() {
    if (Editor.RuntimePtr->GetLoadedScenePath().empty() && !Editor.RuntimePtr->GetSceneEdits().IsEmpty()) {
        OpenDialog(EditorDialog::SavePath);
        return;
    }
    SaveSceneAndModifiedTuning();
    GoOnIfAllSaved();
}

void EditorSession::ImplState::GoOnIfAllSaved() {
    if (!Editor.RuntimePtr->GetSceneEdits().IsEmpty() || !Editor.RuntimePtr->ListUnsavedParticleEffects().empty() ||
        !Editor.DirtyTuningDomains.empty()) {
        Dialog.Error = Editor.StatusBanner;
        Dialog.Kind = EditorDialog::Unsaved;
        return;
    }
    RunAfterUnsaved();
}

void EditorSession::ImplState::PickFilesToImport() {
    if (!Editor.RuntimePtr->GetPlatform()
             .ShowOpenFileDialog("Models, images and sounds", agent::ListAssetImportExtensions())) {
        Editor.StatusBanner = "Import needs the Editor's window";
    }
}

void EditorSession::ImplState::UpdateImports() {
    for (std::string& File : Editor.RuntimePtr->GetPlatform().TakeOpenedFiles()) {
        ImportQueue.push_back(std::move(File));
    }
    if (Dialog.Kind == EditorDialog::Import && ImportConfirmed && !ImportQueue.empty()) {
        // The dialog said "Importing" last frame; the cook runs now, while the Editor waits.
        ImportConfirmed = false;
        const std::string Source = ImportQueue.front();
        const core::Result<core::Json> Imported = Editor.Commands->Invoke(
            "asset_import",
            {{"source_path", Source}, {"target", Dialog.Text}},
            agent::EditSource::Human()
        );
        if (!Imported) {
            Dialog.Error = Imported.error().Message;
            return;
        }
        const core::Json* const Prefab = Imported->Find("prefab");
        const std::string* const PrefabText = Prefab != nullptr ? Prefab->AsString() : nullptr;
        Editor.StatusBanner = PrefabText != nullptr
            ? std::format("Imported {}: drag {} from the Content Browser", Dialog.Text, *PrefabText)
            : std::format("Imported {}", Dialog.Text);
        ImportQueue.pop_front();
        Dialog.Kind = EditorDialog::None;
        if (ContentBrowser != nullptr) {
            ContentBrowser->Refresh();
        }
    }
    if (!Dialog.IsOpen() && !ImportQueue.empty()) {
        OpenDialog(EditorDialog::Import);
    }
}

void EditorSession::ImplState::UpdateDialog() {
    auto& State = Editor.Shell.GetResource<EditorDialogResource>();
    State.Shown = Dialog.IsOpen();
    State.Lines.clear();
    State.Choices.clear();
    State.ShowChoices = false;
    State.Hint = "editor.dialog.path_hint";
    State.ShowField = false;
    State.ShowConfirm = true;
    State.ConfirmDisabled = false;
    State.ShowDiscard = Dialog.Kind == EditorDialog::Unsaved || Dialog.Kind == EditorDialog::Recover;
    State.Discard = Dialog.Kind == EditorDialog::Recover ? "editor.dialog.discard_kept" : "editor.dialog.discard";
    State.ShowCancel = Dialog.Kind != EditorDialog::Recover;
    const auto Line = [&State](std::string Text, std::string Style = "editor_body") {
        State.Lines.push_back(EditorReportItem{.Label = std::move(Text), .Style = std::move(Style)});
    };
    switch (Dialog.Kind) {
        case EditorDialog::None:
            break;
        case EditorDialog::Handoff: {
            State.Title = "Open scene in its game";
            Line(std::format("'{}'", HandoffCandidateScene));
            Line(
                std::format("needs game module '{}', which this executable does not provide.", HandoffCandidateModule)
            );
            const core::Result<std::filesystem::path> ExePath = FindHandoffExecutable(HandoffCandidateModule);
            State.ShowConfirm = ExePath.has_value();
            if (!ExePath) {
                Line(std::format("Cannot reopen: {}", ExePath.error().Message), "editor_error");
                break;
            }
            Line(std::format("Editor will close and reopen in {} on this scene.", ExePath->filename().string()));
            State.Confirm = "OK";
            break;
        }
        case EditorDialog::LoadPath:
        case EditorDialog::SavePath: {
            const bool Saving = Dialog.Kind == EditorDialog::SavePath;
            State.Title = "Scene path";
            Line(Saving ? "Save the scene to:" : "Load the scene at:");
            State.ShowField = true;
            if (!Dialog.Error.empty()) {
                Line(Dialog.Error, "editor_error");
            }
            State.Confirm = Saving ? "Save" : "Load";
            State.ConfirmDisabled = Dialog.Text.empty();
            break;
        }
        case EditorDialog::AddComponent:
        case EditorDialog::SearchCommands:
            State.Title = Dialog.Kind == EditorDialog::SearchCommands ? "Search commands"
                : Effect.Path.empty()                                 ? "Add component"
                : Effect.SelectedEmitter.empty() ? std::string("Add to the effect")
                                                 : std::format("Add to {}", Effect.SelectedEmitter);
            State.ShowField = true;
            State.Hint = "editor.dialog.search_hint";
            State.ShowChoices = true;
            Dialog.UpdateChoices(State);
            State.Confirm = Dialog.Kind == EditorDialog::AddComponent ? "Add" : "Run";
            State.ConfirmDisabled = !Dialog.HasMatches();
            break;
        case EditorDialog::Unsaved:
            State.Title = "Save changes?";
            ListUnsaved(State);
            if (!Dialog.Error.empty()) {
                Line(Dialog.Error, "editor_error");
            }
            State.Confirm = "Save";
            break;
        case EditorDialog::Recover:
            State.Title = "Restore unsaved changes?";
            ListLeftover(State);
            if (!Dialog.Error.empty()) {
                Line(Dialog.Error, "editor_error");
            }
            State.Confirm = "Restore";
            break;
        case EditorDialog::MakePrefab:
            State.Title = "Make prefab";
            Line("Save the entity and everything under it as:");
            State.ShowField = true;
            Line("It becomes an instance of the new prefab.", "editor_muted");
            if (!Dialog.Error.empty()) {
                Line(Dialog.Error, "editor_error");
            }
            State.Confirm = "Make";
            State.ConfirmDisabled = Dialog.Text.empty();
            break;
        case EditorDialog::MakePrefabVariant:
            State.Title = "Make prefab variant";
            Line(std::format("Save a variant of {} as:", FileName(VariantBase)));
            State.ShowField = true;
            Line("It opens in its own window and keeps only what you change there.", "editor_muted");
            Line("Everything else follows the base prefab.", "editor_muted");
            if (!Dialog.Error.empty()) {
                Line(Dialog.Error, "editor_error");
            }
            State.Confirm = "Make";
            State.ConfirmDisabled = Dialog.Text.empty();
            break;
        case EditorDialog::Rename:
            State.Title = "Rename entity";
            Line("New name:");
            State.ShowField = true;
            State.Confirm = "Rename";
            State.ConfirmDisabled = Dialog.Text.empty();
            break;
        case EditorDialog::Import: {
            const std::string& Source = ImportQueue.front();
            State.Title = "Import asset";
            Line(platform::PathToUtf8(platform::Utf8ToPath(Source).filename()));
            const std::optional<agent::AssetImportKind> Kind = FindImportKind(Source);
            if (!Kind.has_value()) {
                Line(
                    agent::ExplainRefusedImport(platform::PathToUtf8(platform::Utf8ToPath(Source).extension())),
                    "editor_error"
                );
                State.ShowConfirm = false;
            } else {
                Line(
                    std::format(
                        "Import this {} to (game://<folder>/<name>, no extension):",
                        agent::AssetImportKindName(*Kind)
                    )
                );
                State.ShowField = true;
                if (*Kind == agent::AssetImportKind::Model) {
                    Line("It also gets a prefab in game://prefabs/ to drag from the Content Browser.", "editor_muted");
                }
                if (ImportConfirmed) {
                    Line("Importing...", "editor_question");
                } else if (!Dialog.Error.empty()) {
                    Line(Dialog.Error, "editor_error");
                }
                State.Confirm = "Import";
                State.ConfirmDisabled = Dialog.Text.empty() || ImportConfirmed;
            }
            if (ImportQueue.size() > 1u) {
                Line(std::format("{} more file(s) after this one.", ImportQueue.size() - 1u), "editor_muted");
            }
            break;
        }
    }
}

void EditorSession::ImplState::ConfirmDialog() {
    const EditorDialog Confirmed = std::exchange(Dialog.Kind, EditorDialog::None);
    switch (Confirmed) {
        case EditorDialog::None:
            break;
        case EditorDialog::Import:
            // Stays open as "Importing" for one frame so the person sees it before the cook holds the Editor.
            Dialog.Kind = EditorDialog::Import;
            ImportConfirmed = true;
            Dialog.Error.clear();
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
            Dialog.RunChoice(Dialog.GetPicked());
            break;
        case EditorDialog::MakePrefab:
            MakePrefabOfSelected();
            break;
        case EditorDialog::MakePrefabVariant:
            MakePrefabVariant();
            break;
        case EditorDialog::SavePath:
            if (const core::Result<void> Saved = SaveSceneAs(Dialog.Text); !Saved) {
                Dialog.Error = Saved.error().Message;
                Dialog.Kind = EditorDialog::SavePath;
            } else if (AfterUnsaved != nullptr) {
                GoOnIfAllSaved();
            }
            break;
        case EditorDialog::LoadPath:
            if (!Dialog.Text.empty()) {
                PickSceneFromMenu(Dialog.Text);
            }
            break;
        case EditorDialog::Rename:
            if (!Dialog.Text.empty()) {
                Editor.EditComponent(
                    Editor.RuntimePtr->GetWorld().GetUuid(Editor.Selection.GetActive()),
                    world::NameComponent::DescribeType().Name,
                    {{"name", Dialog.Text}}
                );
            }
            break;
    }
}

void EditorSession::ImplState::RunDialogAction(const ui::UiRequestedAction& Action) {
    if (!Dialog.IsOpen()) {
        return;
    }
    const auto ConfirmIfAllowed = [this] {
        const bool NeedsText = Dialog.Kind == EditorDialog::LoadPath || Dialog.Kind == EditorDialog::SavePath ||
            Dialog.Kind == EditorDialog::Rename || Dialog.Kind == EditorDialog::Import ||
            Dialog.Kind == EditorDialog::MakePrefab || Dialog.Kind == EditorDialog::MakePrefabVariant;
        const bool CanImport = Dialog.Kind != EditorDialog::Import ||
            (!ImportConfirmed && FindImportKind(ImportQueue.front()).has_value());
        if (Dialog.IsSearch() && !Dialog.HasMatches()) {
            return;
        }
        const bool CanConfirm = Dialog.Kind == EditorDialog::Handoff
            ? FindHandoffExecutable(HandoffCandidateModule).has_value()
            : !(NeedsText && Dialog.Text.empty()) && CanImport;
        if (CanConfirm) {
            ConfirmDialog();
        }
    };
    if (Action.Action == "editor.dialog_cancel"_id) {
        // A confirmed import runs next frame; it cannot be cancelled any more.
        if (Dialog.Kind == EditorDialog::Import && !ImportConfirmed) {
            ImportQueue.pop_front();
        }
        // The kept changes need an answer: no edit is kept while they wait.
        if (!ImportConfirmed && Dialog.Kind != EditorDialog::Recover) {
            Dialog.Kind = EditorDialog::None;
            AfterUnsaved = nullptr;
        }
    } else if (Action.Action == "editor.dialog_field"_id) {
        if (Dialog.Text != Action.Text) {
            Dialog.PickFirst();
        }
        Dialog.Text = Action.Text;
        if (Action.Input == ui::TextInputSubmitted) {
            ConfirmIfAllowed();
        }
    } else if (Action.Action == "editor.dialog_choice"_id && Action.Item.has_value()) {
        Dialog.RunChoice(*Action.Item);
    } else if (Action.Action == "editor.dialog_discard"_id && Dialog.Kind == EditorDialog::Unsaved) {
        Dialog.Kind = EditorDialog::None;
        for (const std::string& Path : Editor.RuntimePtr->ListUnsavedParticleEffects()) {
            Editor.RunAsPerson("particle_reset", {{"path", Path}});
        }
        RunAfterUnsaved();
    } else if (Action.Action == "editor.dialog_discard"_id && Dialog.Kind == EditorDialog::Recover) {
        Dialog.Kind = EditorDialog::None;
        Editor.RunAsPerson("scene_recover", {{"discard", true}});
    } else if (Action.Action == "editor.dialog_confirm"_id) {
        ConfirmIfAllowed();
    }
}

}  // namespace plana::editor
