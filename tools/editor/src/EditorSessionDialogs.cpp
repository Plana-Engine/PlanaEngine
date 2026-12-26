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
#include "plana/runtime/ParticleEffectEdits.h"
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

void AddLine(EditorDialogResource& State, std::string Text, std::string Style = "editor_body") {
    State.Lines.push_back(EditorReportItem{.Label = std::move(Text), .Style = std::move(Style)});
}

}  // namespace

void EditorSession::ImplState::OpenDialog(EditorDialog Kind) {
    // The shell takes no pointer and no text while only the 3D view shows.
    SetImmersive(false);
    Dialog.Kind = Kind;
    if (Kind == EditorDialog::SavePath) {
        const std::string& LoadedPath = Editor.RuntimePtr->GetLoadedScenePath();
        Dialog.Text = LoadedPath.empty() ? MakeNewScenePath() : LoadedPath;
        Dialog.Error.clear();
        Dialog.ReplaceAskedFor.clear();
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
    } else if (Dialog.IsSearch()) {
        Dialog.SetChoices(
            Kind == EditorDialog::SearchCommands   ? ListCommandChoices()
                : Kind == EditorDialog::LoadScene  ? ListSceneChoices()
                : Kind == EditorDialog::PickEntity ? EntityLinks.ListChoices()
                : Kind == EditorDialog::PickAgent  ? ListAgentChoices()
                : Kind == EditorDialog::PickJoint  ? Details.GetBoneRows().ListJointChoices()
                : Effect.Path.empty()              ? Details.ListAddableComponents()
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
    if (Kind == EditorDialog::MakePrefab && Editor.RuntimePtr->HasPlayStarted()) {
        Editor.StatusBanner = Editor.Translate("editor.status.stop_before_prefab");
        return;
    }
    if (Editor.RuntimePtr->GetWorld().IsAlive(Editor.Selection.GetActive()) ||
        (Kind == EditorDialog::AddComponent && !Effect.Path.empty())) {
        OpenDialog(Kind);
    } else {
        Editor.StatusBanner = Editor.Translate("editor.status.select_first");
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
    Editor.StatusBanner = Editor.Translate("editor.status.made_prefab", {{"path", Dialog.Text}});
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
        Editor.StatusBanner = Editor.Translate("editor.status.select_instance");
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
    Editor.StatusBanner = Editor.Translate("editor.status.made_prefab", {{"path", Dialog.Text}});
    if (ContentBrowser != nullptr) {
        ContentBrowser->OpenFileWindow(Dialog.Text);
    }
}

void EditorSession::ImplState::AskAboutUnsaved(agent::WorkLostBy Step, std::function<void()> Then) {
    FinishTyping();
    if (agent::FindUnsavedWork(*Editor.RuntimePtr, Step).IsEmpty()) {
        Then();
        return;
    }
    UnsavedStep = Step;
    AfterUnsaved = std::move(Then);
    Dialog.Error.clear();
    OpenDialog(EditorDialog::Unsaved);
}

void EditorSession::ImplState::AskAboutLeftoverEdits() {
    if (std::exchange(ReturnsFromCrash, false)) {
        Editor.StatusBanner = Editor.Translate("editor.status.crashed");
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
        AddLine(State, std::move(Text));
    };
    Line(Editor.Translate("editor.dialog.leftover"));
    if (const usize Entities = Leftover->CountEntities(); Entities > 0u) {
        Line(Editor.Translate(
            "editor.dialog.leftover_entities",
            {{"count", Entities},
             {"scene", Leftover->ScenePath.empty() ? Editor.Translate("editor.dialog.new_scene") : Leftover->ScenePath}}
        ));
    }
    for (const auto& [Name, Values] : Leftover->Tunings.Members()) {
        Line(Editor.Translate("editor.dialog.leftover_tuning", {{"name", Name}}));
    }
    if (const usize Materials = Leftover->Materials.Size(); Materials > 0u) {
        Line(Editor.Translate("editor.dialog.leftover_materials", {{"count", Materials}}));
    }
    for (const auto& [Path, Values] : Leftover->ParticleEffects.Members()) {
        Line(Editor.Translate("editor.dialog.leftover_effect", {{"path", Path}}));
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
    Editor.StatusBanner = Editor.Translate("editor.status.restored");
    if (const usize Skipped = (*Recovered)["skipped_edit_entities"].Size(); Skipped > 0u) {
        Editor.StatusBanner += "; " + Editor.Translate("editor.status.restore_skipped", {{"count", Skipped}});
    }
    if ((*Recovered)["others_waiting"] != 0u) {
        Editor.StatusBanner += "; " + Editor.Translate("editor.status.restore_others");
    }
    for (const core::Json& Problem : (*Recovered)["problems"].Elements()) {
        Editor.StatusBanner += std::format("; {}", *Problem.AsString());
    }
}

void EditorSession::ImplState::ListUnsaved(EditorDialogResource& State) const {
    constexpr usize ShownEntities = 6;
    const world::World& World = Editor.RuntimePtr->GetWorld();
    const agent::UnsavedWork Work = agent::FindUnsavedWork(*Editor.RuntimePtr, UnsavedStep);
    const auto Line = [&State](std::string Text, std::string Style = "editor_body") {
        AddLine(State, std::move(Text), std::move(Style));
    };
    for (const runtime::UnsavedScene& Unsaved : Work.Scenes) {
        const auto& Edits = Unsaved.Edits.GetEntityEdits();
        const std::string Scene = Unsaved.Path.empty() ? Editor.Translate("editor.dialog.new_scene") : Unsaved.Path;
        Line(Editor.Translate("editor.dialog.unsaved_scene", {{"scene", Scene}, {"count", Edits.size()}}));
        if (Unsaved.Path != Editor.RuntimePtr->GetLoadedScenePath()) {
            continue;  // its entities are not here to name
        }
        for (const auto& [Id, Recorded] : Edits | std::views::take(ShownEntities)) {
            const auto* const Name = World.TryGet<world::NameComponent>(World.FindEntityByUuid(Id));
            std::string Label = Name != nullptr ? Name->Name : Recorded.Header.StringOr("name");
            Label = Label.empty() ? Id.ToString() : std::move(Label);
            Line(Editor.Translate(
                Recorded.Spawned         ? "editor.dialog.unsaved_new"
                    : Recorded.Destroyed ? "editor.dialog.unsaved_deleted"
                                         : "editor.dialog.unsaved_changed",
                {{"name", Label}}
            ));
        }
        if (Edits.size() > ShownEntities) {
            Line(
                Editor.Translate("editor.dialog.unsaved_more", {{"count", Edits.size() - ShownEntities}}),
                "editor_muted"
            );
        }
    }
    for (const std::string& Path : Work.ParticleEffects) {
        Line(Editor.Translate("editor.dialog.unsaved_effect", {{"path", Path}}));
    }
    if (!Work.Tunings.empty()) {
        Line(Editor.Translate("editor.dialog.unsaved_tuning", {{"count", Work.Tunings.size()}}));
    }
    if (!Work.Materials.empty()) {
        Line(Editor.Translate("editor.dialog.unsaved_materials", {{"count", Work.Materials.size()}}));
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
    SaveAll();
    if (UnsavedStep != agent::WorkLostBy::LeavingOpenScene && Editor.RuntimePtr->GetSceneEdits().IsEmpty() &&
        !Editor.RuntimePtr->ListUnsavedScenes().empty()) {
        // Left are the edits of the scene Play began in, which can be saved once it is open again.
        ReturnToEditing();
        SaveAll();
    }
    GoOnIfAllSaved();
}

void EditorSession::ImplState::GoOnIfAllSaved() {
    if (!agent::FindUnsavedWork(*Editor.RuntimePtr, UnsavedStep).IsEmpty()) {
        Dialog.Error = Editor.StatusBanner;
        Dialog.Kind = EditorDialog::Unsaved;
        return;
    }
    RunAfterUnsaved();
}

void EditorSession::ImplState::PickFilesToImport() {
    if (!Editor.RuntimePtr->GetPlatform()
             .ShowOpenFileDialog(Editor.Translate("editor.dialog.import_files"), agent::ListAssetImportExtensions())) {
        Editor.StatusBanner = Editor.Translate("editor.status.import_needs_window");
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
            ? Editor.Translate("editor.status.imported_prefab", {{"path", Dialog.Text}, {"prefab", *PrefabText}})
            : Editor.Translate("editor.status.imported", {{"path", Dialog.Text}});
        ImportQueue.pop_front();
        Dialog.Kind = EditorDialog::None;
    }
    if (!Dialog.IsOpen() && !ImportQueue.empty()) {
        OpenDialog(EditorDialog::Import);
    }
}

bool EditorSession::ImplState::CanLoadScene() const {
    return Dialog.Kind == EditorDialog::LoadScene && (Dialog.HasMatches() || Dialog.Text.ends_with(".json"));
}

void EditorSession::ImplState::DescribeImport(EditorDialogResource& State) const {
    const std::string& Source = ImportQueue.front();
    State.Title = Editor.Translate("editor.dialog.import_asset");
    AddLine(State, platform::PathToUtf8(platform::Utf8ToPath(Source).filename()));
    const std::optional<agent::AssetImportKind> Kind = FindImportKind(Source);
    if (!Kind.has_value()) {
        AddLine(
            State,
            agent::ExplainRefusedImport(platform::PathToUtf8(platform::Utf8ToPath(Source).extension())),
            "editor_error"
        );
        State.ShowConfirm = false;
    } else {
        AddLine(
            State,
            Editor.Translate(
                "editor.dialog.import_to",
                {{"kind", agent::AssetImportKindName(*Kind)}, {"path", "game://<folder>/<name>"}}
            )
        );
        State.ShowField = true;
        if (*Kind == agent::AssetImportKind::Model) {
            AddLine(
                State,
                Editor.Translate("editor.dialog.import_prefab_note", {{"folder", "game://prefabs/"}}),
                "editor_muted"
            );
        }
        if (ImportConfirmed) {
            AddLine(State, Editor.Translate("editor.dialog.importing"), "editor_question");
        } else if (!Dialog.Error.empty()) {
            AddLine(State, Dialog.Error, "editor_error");
        }
        State.Confirm = Editor.Translate("editor.dialog.import");
        State.ConfirmDisabled = Dialog.Text.empty() || ImportConfirmed;
    }
    if (ImportQueue.size() > 1u) {
        AddLine(
            State,
            Editor.Translate("editor.dialog.import_more", {{"count", ImportQueue.size() - 1u}}),
            "editor_muted"
        );
    }
}

void EditorSession::ImplState::UpdateDialog() {
    auto& State = Editor.Shell.GetResource<EditorDialogResource>();
    State.Shown = Dialog.IsOpen();
    State.Lines.clear();
    State.Choices.clear();
    State.Tiles.clear();
    State.PickedPath.clear();
    State.ShowTiles = Dialog.ShowsTiles();
    State.ShowChoices = false;
    State.Hint = "editor.dialog.path_hint";
    State.ShowField = false;
    State.ShowConfirm = true;
    State.ConfirmDisabled = false;
    State.ShowDiscard = Dialog.Kind == EditorDialog::Unsaved || Dialog.Kind == EditorDialog::Recover;
    State.Discard = Dialog.Kind == EditorDialog::Recover ? "editor.dialog.discard_kept" : "editor.dialog.discard";
    // The kept changes need an answer, unless their scene does not open.
    State.ShowCancel = Dialog.Kind != EditorDialog::Recover || !Dialog.Error.empty();
    State.Cancel = Dialog.Kind == EditorDialog::Recover ? "editor.dialog.later" : "editor.dialog.cancel";
    const auto Line = [&State](std::string Text, std::string Style = "editor_body") {
        AddLine(State, std::move(Text), std::move(Style));
    };
    switch (Dialog.Kind) {
        case EditorDialog::None:
            break;
        case EditorDialog::Handoff: {
            State.Title = Editor.Translate("editor.dialog.handoff_title");
            Line(std::format("'{}'", HandoffCandidateScene));
            Line(Editor.Translate("editor.dialog.handoff_module", {{"module", HandoffCandidateModule}}));
            const core::Result<std::filesystem::path> ExePath = FindHandoffExecutable(HandoffCandidateModule);
            State.ShowConfirm = ExePath.has_value() && !Handoff.has_value();
            if (!ExePath) {
                Line(
                    Editor.Translate("editor.dialog.handoff_failed", {{"reason", ExePath.error().Message}}),
                    "editor_error"
                );
                break;
            }
            const std::string Program = platform::PathToUtf8(ExePath->filename());
            Line(Editor.Translate(
                Handoff.has_value() ? "editor.handoff.reopening" : "editor.dialog.handoff_program",
                {{"program", Program}}
            ));
            if (!Dialog.Error.empty()) {
                Line(Dialog.Error, "editor_error");
            }
            State.Confirm = Editor.Translate("editor.dialog.ok");
            break;
        }
        case EditorDialog::LoadScene:
            State.Title = Editor.Translate("editor.dialog.load_scene");
            State.ShowField = true;
            State.Hint = "editor.dialog.search_hint";
            Dialog.UpdateChoices(State);
            State.Confirm = Editor.Translate("editor.dialog.load");
            State.ConfirmDisabled = !CanLoadScene();
            break;
        case EditorDialog::SavePath:
            State.Title = Editor.Translate("editor.dialog.scene_path");
            Line(Editor.Translate("editor.dialog.save_scene_to"));
            State.ShowField = true;
            if (!Dialog.Error.empty()) {
                Line(Dialog.Error, "editor_error");
            }
            if (Dialog.Text == Dialog.ReplaceAskedFor && !Dialog.Text.empty()) {
                Line(Editor.Translate("editor.dialog.replace_question"), "editor_question");
                State.Confirm = Editor.Translate("editor.dialog.replace");
            } else {
                State.Confirm = Editor.Translate("editor.dialog.save");
            }
            State.ConfirmDisabled = Dialog.Text.empty();
            break;
        case EditorDialog::PickAgent:
            State.Title = Editor.Translate("editor.dialog.pick_agent");
            State.ShowField = true;
            State.Hint = "editor.dialog.search_hint";
            State.ShowChoices = true;
            Dialog.UpdateChoices(State);
            State.Confirm = Editor.Translate("editor.dialog.choose");
            State.ConfirmDisabled = !Dialog.HasMatches();
            break;
        case EditorDialog::AddComponent:
        case EditorDialog::PickJoint:
        case EditorDialog::SearchCommands:
            State.Title = Dialog.Kind == EditorDialog::SearchCommands
                ? Editor.Translate("editor.dialog.search_commands")
                : Dialog.Kind == EditorDialog::PickJoint ? Details.GetBoneRows().GetPickTitle()
                : Effect.Path.empty()                    ? Editor.Translate("editor.dialog.add_component")
                : Effect.SelectedEmitter.empty()
                ? Editor.Translate("editor.dialog.add_to_effect")
                : Editor.Translate("editor.dialog.add_to_emitter", {{"name", Effect.SelectedEmitter}});
            State.ShowField = true;
            State.Hint = "editor.dialog.search_hint";
            State.ShowChoices = true;
            Dialog.UpdateChoices(State);
            State.Confirm = Editor.Translate(
                Dialog.Kind == EditorDialog::AddComponent    ? "editor.dialog.add"
                    : Dialog.Kind == EditorDialog::PickJoint ? "editor.dialog.pick"
                                                             : "editor.dialog.run"
            );
            State.ConfirmDisabled = !Dialog.HasMatches();
            break;
        case EditorDialog::PickEntity:
            State.Title = Editor.Translate("editor.dialog.pick_entity", {{"field", EntityLinks.GetFieldLabel()}});
            State.ShowField = true;
            State.Hint = "editor.dialog.search_hint";
            State.ShowChoices = true;
            Dialog.UpdateChoices(State);
            State.Confirm = Editor.Translate("editor.dialog.pick");
            State.ConfirmDisabled = !Dialog.HasMatches();
            State.ShowDiscard = EntityLinks.IsLinked();
            State.Discard = "editor.dialog.clear_link";
            break;
        case EditorDialog::Unsaved:
            State.Title = Editor.Translate("editor.dialog.unsaved_title");
            ListUnsaved(State);
            if (!Dialog.Error.empty()) {
                Line(Dialog.Error, "editor_error");
            }
            State.Confirm = Editor.Translate("editor.dialog.save");
            break;
        case EditorDialog::Recover:
            State.Title = Editor.Translate("editor.dialog.restore_title");
            ListLeftover(State);
            if (!Dialog.Error.empty()) {
                Line(Dialog.Error, "editor_error");
                Line(Editor.Translate("editor.dialog.leftover_later"));
            }
            State.Confirm = Editor.Translate("editor.dialog.restore");
            break;
        case EditorDialog::UndoReply: {
            constexpr usize ShownFiles = 10;
            const std::vector<std::string> Files = ChatPanel->GetUndo().ListFiles();
            State.Title = Editor.Translate("editor.dialog.undo_reply");
            Line(Editor.Translate("editor.dialog.undo_reply_files"));
            for (const std::string& File : Files | std::views::take(ShownFiles)) {
                Line("  " + File);
            }
            if (Files.size() > ShownFiles) {
                Line(
                    Editor.Translate("editor.dialog.unsaved_more", {{"count", Files.size() - ShownFiles}}),
                    "editor_muted"
                );
            }
            State.Confirm = Editor.Translate("editor.item.undo");
            break;
        }
        case EditorDialog::NewChat:
            State.Title = Editor.Translate("editor.dialog.new_chat");
            Line(Editor.Translate("editor.dialog.new_chat_note"));
            State.Confirm = Editor.Translate("editor.chat.new");
            break;
        case EditorDialog::MakePrefab:
            State.Title = Editor.Translate("editor.dialog.make_prefab");
            Line(Editor.Translate("editor.dialog.make_prefab_as"));
            State.ShowField = true;
            Line(Editor.Translate("editor.dialog.make_prefab_note"), "editor_muted");
            if (!Dialog.Error.empty()) {
                Line(Dialog.Error, "editor_error");
            }
            State.Confirm = Editor.Translate("editor.dialog.make");
            State.ConfirmDisabled = Dialog.Text.empty();
            break;
        case EditorDialog::MakePrefabVariant:
            State.Title = Editor.Translate("editor.dialog.make_variant");
            Line(Editor.Translate("editor.dialog.make_variant_as", {{"name", FileName(VariantBase)}}));
            State.ShowField = true;
            Line(Editor.Translate("editor.dialog.make_variant_note"), "editor_muted");
            Line(Editor.Translate("editor.dialog.make_variant_rest"), "editor_muted");
            if (!Dialog.Error.empty()) {
                Line(Dialog.Error, "editor_error");
            }
            State.Confirm = Editor.Translate("editor.dialog.make");
            State.ConfirmDisabled = Dialog.Text.empty();
            break;
        case EditorDialog::Rename:
            State.Title = Editor.Translate("editor.dialog.rename_entity");
            Line(Editor.Translate("editor.dialog.new_name"));
            State.ShowField = true;
            State.Confirm = Editor.Translate("editor.dialog.rename");
            State.ConfirmDisabled = Dialog.Text.empty();
            break;
        case EditorDialog::Import:
            DescribeImport(State);
            break;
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
            AskAboutUnsaved(agent::WorkLostBy::Quitting, [this] {
                if (const core::Result<void> Started =
                        RequestSceneHandoff(HandoffCandidateScene, HandoffCandidateModule);
                    !Started) {
                    ShowHandoffFailure(Started.error().Message);
                }
            });
            break;
        case EditorDialog::Unsaved:
            SaveUnsavedAndGoOn();
            break;
        case EditorDialog::Recover:
            RecoverLeftoverEdits();
            break;
        case EditorDialog::AddComponent:
        case EditorDialog::PickEntity:
        case EditorDialog::PickJoint:
        case EditorDialog::SearchCommands:
        case EditorDialog::PickAgent:
            Dialog.RunChoice(Dialog.GetPicked());
            break;
        case EditorDialog::MakePrefab:
            MakePrefabOfSelected();
            break;
        case EditorDialog::MakePrefabVariant:
            MakePrefabVariant();
            break;
        case EditorDialog::SavePath:
            if (Dialog.Text != Editor.RuntimePtr->GetLoadedScenePath() && Dialog.Text != Dialog.ReplaceAskedFor &&
                Editor.RuntimePtr->GetVfs().Exists(Dialog.Text)) {
                Dialog.ReplaceAskedFor = Dialog.Text;
                Dialog.Kind = EditorDialog::SavePath;
            } else if (const core::Result<void> Saved = SaveSceneAs(Dialog.Text); !Saved) {
                Dialog.Error = Saved.error().Message;
                Dialog.Kind = EditorDialog::SavePath;
            } else if (AfterUnsaved != nullptr) {
                SaveUnsavedAndGoOn();
            }
            break;
        case EditorDialog::LoadScene:
            if (Dialog.HasMatches()) {
                Dialog.RunChoice(Dialog.GetPicked());
            } else {
                PickScene(Dialog.Text);
            }
            break;
        case EditorDialog::UndoReply:
            ChatPanel->UndoLastReply();
            break;
        case EditorDialog::NewChat:
            ChatPanel->StartNewChat(NewChatAgent);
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
        const bool NeedsText = Dialog.Kind == EditorDialog::SavePath || Dialog.Kind == EditorDialog::Rename ||
            Dialog.Kind == EditorDialog::Import || Dialog.Kind == EditorDialog::MakePrefab ||
            Dialog.Kind == EditorDialog::MakePrefabVariant;
        const bool CanImport = Dialog.Kind != EditorDialog::Import ||
            (!ImportConfirmed && FindImportKind(ImportQueue.front()).has_value());
        if (Dialog.IsSearch() && !Dialog.HasMatches() && !CanLoadScene()) {
            return;
        }
        const bool CanConfirm = Dialog.Kind == EditorDialog::Handoff
            ? !Handoff.has_value() && FindHandoffExecutable(HandoffCandidateModule).has_value()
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
        if (!ImportConfirmed && (Dialog.Kind != EditorDialog::Recover || !Dialog.Error.empty())) {
            Handoff.reset();
            AfterUnsaved = nullptr;
            if (std::exchange(Dialog.Kind, EditorDialog::None) == EditorDialog::Recover) {
                Editor.RunAsPerson("scene_recover", {{"put_off", true}});
            }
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
        Dialog.ClickChoice(*Action.Item);
    } else if (Action.Action == "editor.dialog_discard"_id && Dialog.Kind == EditorDialog::Unsaved) {
        Dialog.Kind = EditorDialog::None;
        for (const std::string& Path : Editor.RuntimePtr->GetParticleEffectEdits().ListUnsaved()) {
            Editor.RunAsPerson("particle_reset", {{"path", Path}});
        }
        RunAfterUnsaved();
    } else if (Action.Action == "editor.dialog_discard"_id && Dialog.Kind == EditorDialog::Recover) {
        Dialog.Kind = EditorDialog::None;
        Editor.RunAsPerson("scene_recover", {{"discard", true}});
    } else if (Action.Action == "editor.dialog_discard"_id && Dialog.Kind == EditorDialog::PickEntity) {
        Dialog.Kind = EditorDialog::None;
        EntityLinks.Unlink();
    } else if (Action.Action == "editor.dialog_confirm"_id) {
        ConfirmIfAllowed();
    }
}

}  // namespace plana::editor
