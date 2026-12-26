#include <algorithm>
#include <filesystem>
#include <format>
#include <functional>
#include <iterator>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "EditorSessionState.h"
#include "EntityRows.h"
#include "FilePathText.h"
#include "plana/agent/AssetImport.h"
#include "plana/core/AsciiText.h"
#include "plana/core/AssetPath.h"
#include "plana/platform/FileSystem.h"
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

// A bare name goes into the folder of the file's kind.
[[nodiscard]] std::string CompleteImportTarget(std::string_view Typed, const std::string& SourcePath) {
    std::string Target(core::TrimAscii(Typed));
    const std::optional<agent::AssetImportKind> Kind = FindImportKind(SourcePath);
    if (Target.contains("://") || !Kind.has_value()) {
        return Target;
    }
    const std::string Default = agent::MakeDefaultImportTarget(SourcePath, *Kind);
    return Target.contains('/') ? std::format("game://{}", Target)
                                : std::format("{}{}", Default.substr(0, Default.rfind('/') + 1u), Target);
}

// The usual target, with a number when files of that name are there: a name without Latin letters gives "imported".
[[nodiscard]] std::string MakeFreeImportTarget(
    const platform::VirtualFileSystem& Vfs,
    const std::string& SourcePath,
    agent::AssetImportKind Kind
) {
    const std::string Wanted = agent::MakeDefaultImportTarget(SourcePath, Kind);
    const std::filesystem::path Folder = platform::Utf8ToPath(Vfs.ResolveMountedWritePath(Wanted)).parent_path();
    std::set<std::string> Taken;
    std::error_code Error;
    for (const std::filesystem::directory_entry& File : std::filesystem::directory_iterator(Folder, Error)) {
        const std::string Name = platform::PathToUtf8(File.path().filename());
        Taken.insert(Name.substr(0, Name.find('.')));
    }
    std::string Free = Wanted;
    for (u32 Number = 2; Taken.contains(Free.substr(Free.rfind('/') + 1u)); ++Number) {
        Free = std::format("{}_{}", Wanted, Number);
    }
    return Free;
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
    // A field behind the dialog takes what was typed so far and none of the keys for the dialog.
    std::vector<ui::UiRequestedAction> Typed = Editor.Shell.FinishTyping();
    std::erase_if(Typed, [](const ui::UiRequestedAction& Action) {
        return Action.Action == "editor.dialog_field"_id;
    });
    PendingShellActions.insert(PendingShellActions.end(), Typed.begin(), Typed.end());
    Dialog.Kind = Kind;
    Dialog.Error.clear();
    Dialog.ReplaceAskedFor.clear();
    Dialog.Target = ReadSelectedId();
    if (Kind == EditorDialog::SavePath) {
        const std::string& LoadedPath = Editor.RuntimePtr->GetLoadedScenePath();
        Dialog.Text = LoadedPath.empty() ? MakeNewScenePath() : LoadedPath;
        Dialog.SharedPrefabs.clear();
        for (const std::string& Path : Editor.RuntimePtr->ListPrefabFilesOfSave({})) {
            Dialog.SharedPrefabs += (Dialog.SharedPrefabs.empty() ? "" : ", ") + Path;
        }
        Dialog.EditText();
    } else if (Kind == EditorDialog::Rename) {
        const auto* const Name =
            std::as_const(Editor.RuntimePtr->GetWorld()).TryGet<world::NameComponent>(Editor.Selection.GetActive());
        Dialog.Text = Name != nullptr ? Name->Name : std::string();
        Dialog.EditText();
    } else if (Kind == EditorDialog::Import) {
        const std::optional<agent::AssetImportKind> ImportKind = FindImportKind(ImportQueue.front());
        Dialog.Text = ImportKind.has_value()
            ? MakeFreeImportTarget(Editor.RuntimePtr->GetVfs(), ImportQueue.front(), *ImportKind)
            : std::string();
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
        Dialog.EditText();
    } else if (Kind == EditorDialog::MakePrefabVariant) {
        std::string_view Name = FileName(VariantBase);
        Name.remove_suffix(core::PrefabFileSuffix.size());
        Dialog.Text = std::format("{}://prefabs/{}_variant{}", GetNewFileMount(), Name, core::PrefabFileSuffix);
        Dialog.EditText();
    } else if (Dialog.IsSearch()) {
        Dialog.SetChoices(
            Kind == EditorDialog::SearchCommands     ? ListCommandChoices()
                : Kind == EditorDialog::LoadScene    ? ListSceneChoices()
                : Kind == EditorDialog::PickEntity   ? EntityLinks.ListChoices()
                : Kind == EditorDialog::PickAgent    ? ListAgentChoices()
                : Kind == EditorDialog::PickChatMode ? ListChatModeChoices()
                : Kind == EditorDialog::PickJoint    ? Details.GetBoneRows().ListJointChoices()
                : Effect.Path.empty()                ? Details.ListAddableComponents()
                                                     : ListEffectAdditions()
        );
    }
    // Shown this frame even when a shortcut opens it: a hidden field loses the typing.
    UpdateDialog();
}

core::Uuid EditorSession::ImplState::ReadSelectedId() const {
    return HasSelected() ? Editor.RuntimePtr->GetWorld().GetUuid(Editor.Selection.GetActive()) : core::Uuid{};
}

std::optional<std::string> EditorSession::ImplState::CompleteDialogPath() const {
    const std::string& Loaded = Editor.RuntimePtr->GetLoadedScenePath();
    const bool Prefab = Dialog.Kind == EditorDialog::MakePrefab || Dialog.Kind == EditorDialog::MakePrefabVariant ||
        (Dialog.Kind == EditorDialog::SavePath && Loaded.ends_with(core::PrefabFileSuffix));
    const bool OfEffect = Dialog.Kind == EditorDialog::SavePath && Loaded.ends_with(core::ParticleEffectFileSuffix);
    FilePathDefaults Defaults{.Mount = GetNewFileMount(), .Folder = "scenes", .Suffix = SceneFileSuffix};
    if (Prefab) {
        Defaults = {.Mount = GetNewFileMount(), .Folder = "prefabs", .Suffix = core::PrefabFileSuffix};
    } else if (OfEffect) {
        Defaults = {.Mount = GetNewFileMount(), .Folder = "particles", .Suffix = core::ParticleEffectFileSuffix};
    }
    return CompleteFilePath(FindContentPath(Editor.RuntimePtr->GetVfs(), Dialog.Text), Defaults);
}

std::string_view EditorSession::ImplState::GetNewFileMount() const {
    return Editor.RuntimePtr->GetVfs().ResolveMountedWritePath("game://scenes/").empty() ? "engine" : "game";
}

void EditorSession::ImplState::OpenForSelected(EditorDialog Kind) {
    if (Kind == EditorDialog::MakePrefab && Editor.RuntimePtr->HasPlayStarted()) {
        Editor.ShowStatus(Editor.Translate("editor.status.stop_before_prefab"));
        return;
    }
    if ((Kind == EditorDialog::AddComponent && Effect.IsOpen()) || RequireSelected()) {
        OpenDialog(Kind);
    }
}

void EditorSession::ImplState::MakePrefabOfTarget(const std::string& Path) {
    const core::Json Params{{"uuid", Dialog.Target.ToString()}, {"path", Path}};
    if (const core::Result<core::Json> Made = Editor.InvokeAsPerson("prefab_create", Params); !Made) {
        KeepDialog(EditorDialog::MakePrefab, Made.error().Message);
        return;
    }
    Editor.Selection.Set(Editor.RuntimePtr->GetWorld().FindEntityByUuid(Dialog.Target));
    Editor.ShowStatus(Editor.Translate("editor.status.made_prefab", {{"path", Path}}));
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
        Editor.ShowStatus(Editor.Translate("editor.status.select_instance"));
        return;
    }
    OpenDialog(EditorDialog::MakePrefabVariant);
}

void EditorSession::ImplState::MakePrefabVariant(const std::string& Path) {
    const core::Json Params{{"base", VariantBase}, {"path", Path}};
    if (const core::Result<core::Json> Made = Editor.InvokeAsPerson("prefab_create_variant", Params); !Made) {
        KeepDialog(EditorDialog::MakePrefabVariant, Made.error().Message);
        return;
    }
    Editor.ShowStatus(Editor.Translate("editor.status.made_prefab", {{"path", Path}}));
    if (ContentBrowser != nullptr) {
        ContentBrowser->OpenFileWindow(Path);
    }
}

void EditorSession::ImplState::AskAboutUnsaved(agent::WorkLostBy Step, std::function<void()> Then) {
    FinishTyping();
    if (agent::FindUnsavedWork(*Editor.RuntimePtr, Step).IsEmpty() && !StopsAiWork(Step)) {
        Then();
        return;
    }
    UnsavedStep = Step;
    AfterUnsaved = std::move(Then);
    OpenDialog(EditorDialog::Unsaved);
}

bool EditorSession::ImplState::StopsAiWork(agent::WorkLostBy Step) const {
    return Step == agent::WorkLostBy::Quitting && ChatPanel != nullptr && ChatPanel->IsBusy();
}

void EditorSession::ImplState::AskToQuit() {
    AskAboutUnsaved(agent::WorkLostBy::Quitting, [this] {
        Editor.RuntimePtr->GetPlatform().RequestQuit();
    });
}

void EditorSession::ImplState::KeepDialog(EditorDialog Kind, std::string Error) {
    Dialog.Kind = Kind;
    Dialog.Error = std::move(Error);
    Dialog.EditText();
}

void EditorSession::ImplState::AskAboutLeftoverEdits() {
    if (std::exchange(ReturnsFromCrash, false)) {
        Editor.ShowStatus(Editor.Translate("editor.status.crashed"));
        if (Editor.Commands->GetUnsavedEditsFile().GetLeftover().has_value()) {
            const std::string Crashed = Editor.GetStatus();
            RecoverLeftoverEdits();
            Editor.ShowStatus(std::format("{}. {}", Crashed, Editor.GetStatus()));
        }
    }
    if (const std::string File = Editor.Commands->GetUnsavedEditsFile().TakeUnreadable(); !File.empty()) {
        Editor.ShowError(Editor.Translate("editor.status.unreadable_edits", {{"path", File}}));
    }
    const bool Waiting = Editor.Commands->GetUnsavedEditsFile().GetLeftover().has_value();
    if (Waiting && !Dialog.IsOpen()) {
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
        KeepDialog(EditorDialog::Recover, Recovered.error().Message);
        return;
    }
    ShowOpenedScene(Editor.RuntimePtr->GetLoadedScenePath());
    Editor.ShowStatus(Editor.Translate("editor.status.restored"));
    if (const usize Skipped = (*Recovered)["skipped_edit_entities"].Size(); Skipped > 0u) {
        Editor.AddStatus("; " + Editor.Translate("editor.status.restore_skipped", {{"count", Skipped}}));
    }
    if ((*Recovered)["others_waiting"] != 0u) {
        Editor.AddStatus("; " + Editor.Translate("editor.status.restore_others"));
    }
    for (const core::Json& Problem : (*Recovered)["problems"].Elements()) {
        Editor.AddStatus(std::format("; {}", *Problem.AsString()));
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
    if (StopsAiWork(UnsavedStep)) {
        Line(Editor.Translate("editor.dialog.ai_works"), "editor_question");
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
        KeepDialog(EditorDialog::Unsaved, Editor.GetStatus());
        return;
    }
    RunAfterUnsaved();
}

void EditorSession::ImplState::PickFilesToImport() {
    if (!Editor.RuntimePtr->GetPlatform()
             .ShowOpenFileDialog(Editor.Translate("editor.dialog.import_files"), agent::ListAssetImportExtensions())) {
        Editor.ShowStatus(Editor.Translate("editor.status.import_needs_window"));
    }
}

// Files of the open content are opened, a folder gives what is in it, and everything else is offered for import.
bool EditorSession::ImplState::OpenDroppedFile(std::string File) {
    std::error_code Error;
    if (const std::filesystem::path Folder = platform::Utf8ToPath(File); std::filesystem::is_directory(Folder, Error)) {
        std::vector<std::string> Inside;
        for (const std::filesystem::directory_entry& Entry : std::filesystem::directory_iterator(Folder, Error)) {
            if (std::string Path = platform::PathToUtf8(Entry.path()); FindImportKind(Path).has_value()) {
                Inside.push_back(std::move(Path));
            }
        }
        if (Inside.empty()) {
            Editor.ShowError(Editor.Translate("editor.status.nothing_to_import", {{"path", File}}));
        }
        std::ranges::sort(Inside);
        ImportQueue.insert(std::next(ImportQueue.begin()), Inside.begin(), Inside.end());
        return true;
    }
    const std::string Path = FindContentPath(Editor.RuntimePtr->GetVfs(), File);
    if (!Path.contains("://")) {
        return false;
    }
    if (Path.ends_with(SceneFileSuffix)) {
        PickScene(Path);
        return true;
    }
    if (Path.ends_with(core::PrefabFileSuffix) || Path.ends_with(core::ParticleEffectFileSuffix)) {
        ContentBrowser->OpenFileWindow(Path);
        Editor.ShowStatus(ContentBrowser->GetStatus());
        return true;
    }
    return false;
}

bool EditorSession::ImplState::CanImportFront() const {
    return FindImportKind(ImportQueue.front()).has_value() &&
        !Editor.RuntimePtr->GetVfs().ResolveMountedWritePath("game://models").empty();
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
        Editor.ShowStatus(
            PrefabText != nullptr
                ? Editor.Translate("editor.status.imported_prefab", {{"path", Dialog.Text}, {"prefab", *PrefabText}})
                : Editor.Translate("editor.status.imported", {{"path", Dialog.Text}})
        );
        ImportQueue.pop_front();
        Dialog.Kind = EditorDialog::None;
    }
    if (Dialog.IsOpen() || ImportQueue.empty()) {
        return;
    }
    if (OpenDroppedFile(ImportQueue.front())) {
        ImportQueue.pop_front();
    } else {
        OpenDialog(EditorDialog::Import);
    }
}

bool EditorSession::ImplState::CanLoadScene() const {
    return Dialog.Kind == EditorDialog::LoadScene && (Dialog.HasMatches() || CompleteDialogPath().has_value());
}

void EditorSession::ImplState::ShowDialogError(EditorDialogResource& State) const {
    if (!Dialog.Error.empty()) {
        AddLine(State, Dialog.Error, "editor_error");
    }
}

void EditorSession::ImplState::ShowDialogPath(EditorDialogResource& State) const {
    const std::optional<std::string> Path = CompleteDialogPath();
    State.ConfirmDisabled = !Path.has_value();
    if (Path.has_value() && *Path != Dialog.Text) {
        AddLine(State, Editor.Translate("editor.dialog.saved_as", {{"path", *Path}}), "editor_muted");
    }
    if (Path.has_value() && Path->ends_with(SceneFileSuffix) && !IsLoadableScenePath(*Path)) {
        AddLine(State, Editor.Translate("editor.dialog.not_listed"), "editor_question");
    }
    ShowDialogError(State);
}

std::string EditorSession::ImplState::DescribeDialogTarget() const {
    const world::World& World = Editor.RuntimePtr->GetWorld();
    const world::EntityId Target = World.FindEntityByUuid(Dialog.Target);
    return Target.IsValid() ? EntityLabel(World, Target) : Editor.Translate("editor.dialog.target_gone");
}

void EditorSession::ImplState::ShowOnlyTarget(EditorDialogResource& State) const {
    if (const usize Count = Editor.Selection.GetAll().size(); Count > 1u) {
        AddLine(
            State,
            Editor.Translate("editor.dialog.only_one", {{"name", DescribeDialogTarget()}, {"count", Count}}),
            "editor_question"
        );
    }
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
    } else if (!CanImportFront()) {
        AddLine(State, Editor.Translate("editor.dialog.import_needs_game"), "editor_error");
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
            ShowDialogError(State);
            break;
        case EditorDialog::SavePath:
            State.Title = Editor.Translate("editor.dialog.scene_path");
            Line(Editor.Translate("editor.dialog.save_scene_to"));
            State.ShowField = true;
            ShowDialogPath(State);
            if (!Dialog.SharedPrefabs.empty()) {
                Line(
                    Editor.Translate("editor.dialog.saves_prefabs", {{"prefabs", Dialog.SharedPrefabs}}),
                    "editor_question"
                );
            }
            if (CompleteDialogPath() == Dialog.ReplaceAskedFor) {
                Line(Editor.Translate("editor.dialog.replace_question"), "editor_question");
                State.Confirm = Editor.Translate("editor.dialog.replace");
            } else {
                State.Confirm = Editor.Translate("editor.dialog.save");
            }
            break;
        case EditorDialog::PickAgent:
        case EditorDialog::PickChatMode:
            State.Title = Editor.Translate(
                Dialog.Kind == EditorDialog::PickAgent ? "editor.dialog.pick_agent" : "editor.dialog.pick_chat_mode"
            );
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
            ListUnsaved(State);
            ShowDialogError(State);
            if (agent::FindUnsavedWork(*Editor.RuntimePtr, UnsavedStep).IsEmpty()) {
                State.Title = Editor.Translate("editor.dialog.quit_title");
                State.Confirm = Editor.Translate("editor.dialog.quit");
                State.ShowDiscard = false;
            } else {
                State.Title = Editor.Translate("editor.dialog.unsaved_title");
                State.Confirm = Editor.Translate("editor.dialog.save");
            }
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
            State.Title = Editor.Translate("editor.dialog.make_prefab", {{"name", DescribeDialogTarget()}});
            Line(Editor.Translate("editor.dialog.make_prefab_as"));
            State.Hint = "editor.dialog.prefab_hint";
            State.ShowField = true;
            ShowOnlyTarget(State);
            Line(Editor.Translate("editor.dialog.make_prefab_note"), "editor_muted");
            ShowDialogPath(State);
            State.Confirm = Editor.Translate("editor.dialog.make");
            break;
        case EditorDialog::MakePrefabVariant:
            State.Title = Editor.Translate("editor.dialog.make_variant");
            State.Hint = "editor.dialog.prefab_hint";
            Line(Editor.Translate("editor.dialog.make_variant_as", {{"name", FileName(VariantBase)}}));
            State.ShowField = true;
            Line(Editor.Translate("editor.dialog.make_variant_note"), "editor_muted");
            Line(Editor.Translate("editor.dialog.make_variant_rest"), "editor_muted");
            ShowDialogPath(State);
            State.Confirm = Editor.Translate("editor.dialog.make");
            break;
        case EditorDialog::Rename:
            State.Title = Editor.Translate("editor.dialog.rename_entity", {{"name", DescribeDialogTarget()}});
            State.Hint = "editor.field.empty";
            Line(Editor.Translate("editor.dialog.new_name"));
            State.ShowField = true;
            ShowOnlyTarget(State);
            ShowDialogError(State);
            State.Confirm = Editor.Translate("editor.dialog.rename");
            State.ConfirmDisabled = core::TrimAscii(Dialog.Text).empty();
            break;
        case EditorDialog::Import:
            State.Hint = "editor.dialog.import_hint";
            DescribeImport(State);
            break;
    }
}

void EditorSession::ImplState::ConfirmDialog() {
    const std::string FilePath = CompleteDialogPath().value_or(std::string{});
    if (Dialog.AsksForPath() && FilePath.empty()) {
        Dialog.Error = Editor.Translate("editor.dialog.no_file_name");
        return;
    }
    const EditorDialog Confirmed = std::exchange(Dialog.Kind, EditorDialog::None);
    switch (Confirmed) {
        case EditorDialog::None:
            break;
        case EditorDialog::Import:
            // Stays open as "Importing" for one frame so the person sees it before the cook holds the Editor.
            Dialog.Kind = EditorDialog::Import;
            ImportConfirmed = true;
            Dialog.Text = CompleteImportTarget(Dialog.Text, ImportQueue.front());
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
        case EditorDialog::PickChatMode:
            Dialog.RunChoice(Dialog.GetPicked());
            break;
        case EditorDialog::MakePrefab:
            MakePrefabOfTarget(FilePath);
            break;
        case EditorDialog::MakePrefabVariant:
            MakePrefabVariant(FilePath);
            break;
        case EditorDialog::SavePath:
            if (FilePath != Editor.RuntimePtr->GetLoadedScenePath() && FilePath != Dialog.ReplaceAskedFor &&
                Editor.RuntimePtr->GetVfs().Exists(FilePath)) {
                Dialog.ReplaceAskedFor = FilePath;
                Dialog.Kind = EditorDialog::SavePath;
            } else if (const core::Result<void> Saved = SaveSceneAs(FilePath); !Saved) {
                KeepDialog(EditorDialog::SavePath, Saved.error().Message);
            } else if (AfterUnsaved != nullptr) {
                SaveUnsavedAndGoOn();
            }
            break;
        case EditorDialog::LoadScene:
            if (Dialog.HasMatches()) {
                Dialog.RunChoice(Dialog.GetPicked());
            } else if (const core::Result<core::Json> File = Editor.RuntimePtr->GetVfs().ReadJson(FilePath); !File) {
                // Before the question about unsaved changes, which would be asked for nothing.
                KeepDialog(EditorDialog::LoadScene, File.error().Message);
            } else {
                PickScene(FilePath);
            }
            break;
        case EditorDialog::UndoReply:
            ChatPanel->UndoLastReply();
            break;
        case EditorDialog::NewChat:
            ChatPanel->StartNewChat(NewChatAgent);
            break;
        case EditorDialog::Rename:
            if (const core::Result<core::Json> Renamed = Editor.InvokeAsPerson(
                    "entity_patch",
                    {{"uuid", Dialog.Target.ToString()}, {"set_name", Dialog.Text}}
                );
                !Renamed) {
                KeepDialog(EditorDialog::Rename, Renamed.error().Message);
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
        const bool CanImport = Dialog.Kind != EditorDialog::Import || (!ImportConfirmed && CanImportFront());
        if (Dialog.IsSearch()) {
            // Enter can come in the same frame as the last letter.
            Dialog.Search();
        }
        if (Dialog.IsSearch() && !Dialog.HasMatches() && !CanLoadScene()) {
            return;
        }
        const bool CanConfirm = Dialog.Kind == EditorDialog::Handoff
            ? !Handoff.has_value() && FindHandoffExecutable(HandoffCandidateModule).has_value()
            : !(NeedsText && core::TrimAscii(Dialog.Text).empty()) && CanImport;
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
            Dialog.Error.clear();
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
