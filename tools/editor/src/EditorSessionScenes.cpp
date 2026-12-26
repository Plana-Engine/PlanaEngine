#include <algorithm>
#include <filesystem>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "EditorSessionState.h"
#include "ViewMenu.h"
#include "plana/core/Log.h"
#include "plana/core/Uuid.h"
#include "plana/gameplay/GameModule.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/FileUtility.h"
#include "plana/runtime/ParticleEffectEdits.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/World.h"

namespace plana::editor {

namespace {

[[nodiscard]] std::string DescribeSavedScene(const EditorShell& Shell, std::string_view Path, const core::Json& Saved) {
    std::string Text = Shell.Translate("editor.status.saved", {{"name", std::format("'{}'", Path)}});
    if (const usize Skipped = Saved["skipped_uuids"].Size(); Skipped > 0u) {
        Text += "; " + Shell.Translate("editor.status.save_skipped", {{"count", Skipped}});
    }
    const core::Json* const Prefabs = Saved.Find("prefabs");
    if (Prefabs == nullptr) {
        return Text;
    }
    for (const core::Json& Prefab : Prefabs->Elements()) {
        const core::Json* const Live = Prefab.Find("live_instances");
        const u32 LiveCount = Live != nullptr ? Live->AsU32().value_or(0u) : 0u;
        Text +=
            Shell.Translate("editor.status.saved_prefab", {{"path", Prefab.StringOr("path")}, {"count", LiveCount}});
        const core::Json* const Overruled = Prefab.Find("overruled_values");
        if (const u32 Count = Overruled != nullptr ? Overruled->AsU32().value_or(0u) : 0u; Count > 0u) {
            Text += "; " + Shell.Translate("editor.status.save_overruled", {{"count", Count}});
        }
    }
    return Text;
}

[[nodiscard]] std::vector<core::Uuid> ReadUuids(const core::Json& Texts) {
    std::vector<core::Uuid> Ids;
    for (const core::Json& Text : Texts.Elements()) {
        if (const std::optional<core::Uuid> Id = core::Uuid::Parse(*Text.AsString())) {
            Ids.push_back(*Id);
        }
    }
    return Ids;
}

}  // namespace

std::string_view EditorSession::ImplState::GetActiveGameName() const noexcept {
    const gameplay::IGameModule* Module =
        (Editor.RuntimePtr != nullptr) ? Editor.RuntimePtr->TryGetGameModule() : nullptr;
    return (Module != nullptr) ? Module->GetName() : std::string_view{};
}

std::string EditorSession::ImplState::ReadSceneRequiredModule(std::string_view ScenePath) const {
    if (Editor.RuntimePtr == nullptr) {
        return {};
    }
    const core::Result<core::Json> Root = Editor.RuntimePtr->GetVfs().ReadJson(ScenePath);
    if (!Root) {
        PLANA_LOG_WARN("Which game a scene needs is not known: {}", Root.error().Message);
        return {};
    }
    return Root->StringOr("required_game_module");
}

std::filesystem::path EditorSession::ImplState::ResolveProjectRegistryPath() const {
    if (!Config.ProjectRegistryPath.empty()) {
        return {Config.ProjectRegistryPath};
    }
    return platform::Utf8ToPath(platform::VirtualFileSystem::GetExecutableDirectory()) / "projects.json";
}

core::Result<core::Json> EditorSession::ImplState::ReadProjectRegistry() const {
    const std::filesystem::path RegistryPath = ResolveProjectRegistryPath();
    core::Result<core::Json> Registry = platform::ReadJsonFile(RegistryPath);
    if (!Registry && Registry.error().Code == core::ErrorCode::NotFound) {
        return core::Fail(
            core::ErrorCode::NotFound,
            Editor.Translate("editor.handoff.no_registry", {{"path", RegistryPath.string()}})
        );
    }
    return Registry;
}

std::vector<GameProjectScene> EditorSession::ImplState::ListOtherProjectScenes() const {
    const core::Result<core::Json> Registry = ReadProjectRegistry();
    if (!Registry) {
        if (Registry.error().Code != core::ErrorCode::NotFound) {
            PLANA_LOG_WARN("The scenes of the other games are not listed: {}", Registry.error().Message);
        }
        return {};
    }
    return ListRegisteredGameScenes(*Registry, GetActiveGameName());
}

core::Result<std::filesystem::path> EditorSession::ImplState::FindHandoffExecutable(std::string_view GameModule) const {
    const std::filesystem::path RegistryPath = ResolveProjectRegistryPath();
    core::Result<core::Json> Registry = ReadProjectRegistry();
    if (!Registry) {
        return core::Fail(std::move(Registry).error());
    }
    const std::string Executable = FindProjectExecutable(*Registry, GameModule);
    if (Executable.empty()) {
        return core::Fail(
            core::ErrorCode::NotFound,
            Editor.Translate("editor.handoff.no_project", {{"module", GameModule}})
        );
    }
    std::filesystem::path ExePath = RegistryPath.parent_path() / Executable;
    if (!std::filesystem::exists(ExePath)) {
        return core::Fail(
            core::ErrorCode::NotFound,
            Editor.Translate("editor.handoff.not_built", {{"path", ExePath.string()}})
        );
    }
    return ExePath;
}

core::Result<void> EditorSession::ImplState::RequestSceneHandoff(std::string_view ScenePath) {
    return RequestSceneHandoff(ScenePath, ReadSceneRequiredModule(ScenePath));
}

core::Result<void> EditorSession::ImplState::RequestSceneHandoff(std::string_view ScenePath, std::string_view Module) {
    if (Editor.RuntimePtr == nullptr) {
        return core::Fail(core::ErrorCode::Refused, "Editor session is not attached to a Runtime");
    }
    if (Module.empty() || Module == GetActiveGameName()) {
        return core::Fail(
            core::ErrorCode::Refused,
            Editor.Translate("editor.handoff.not_needed", {{"scene", ScenePath}})
        );
    }
    core::Result<std::filesystem::path> Found = FindHandoffExecutable(Module);
    if (!Found) {
        return core::Fail(
            Found.error().Code,
            Editor.Translate("editor.handoff.failed", {{"scene", ScenePath}, {"reason", Found.error().Message}})
        );
    }
    const std::filesystem::path& ExePath = *Found;
    const u32 ThisProcess = platform::GetCurrentProcessIdentifier();
    platform::ProcessLaunchRequest Launch{
        .ExecutablePath = platform::PathToUtf8(ExePath),
        .Arguments = BuildSceneHandoffArguments(Editor.RuntimePtr->GetConfig(), ScenePath),
    };
    Launch.Arguments.insert(Launch.Arguments.end(), {"--takes-over", std::to_string(ThisProcess)});
    std::error_code Error;
    std::filesystem::remove(GetTakeOverMark(ThisProcess), Error);
    u32 Process = 0;
    if (core::Result<void> Started = platform::LaunchProcess(Launch, &Process); !Started) {
        return Started;
    }
    Handoff = Process;
    HandoffCandidateScene = ScenePath;
    HandoffCandidateModule = Module;
    Dialog.Error.clear();
    OpenDialog(EditorDialog::Handoff);
    PLANA_LOG_INFO(
        "Scene '{}' needs game module '{}': opening the Editor in '{}', then closing this one",
        ScenePath,
        Module,
        ExePath.filename().string()
    );
    return {};
}

void EditorSession::ImplState::ShowHandoffFailure(std::string Reason) {
    Handoff.reset();
    Dialog.Error = std::move(Reason);
    Dialog.Kind = EditorDialog::Handoff;
}

void EditorSession::ImplState::UpdateHandoff() {
    if (!Handoff.has_value()) {
        return;
    }
    const std::filesystem::path Mark = GetTakeOverMark(platform::GetCurrentProcessIdentifier());
    std::error_code Error;
    if (std::filesystem::remove(Mark, Error)) {
        Handoff.reset();
        Dialog.Kind = EditorDialog::None;
        AskAboutUnsaved(agent::WorkLostBy::Quitting, [this] {
            Editor.RuntimePtr->GetPlatform().RequestQuit();
        });
    } else if (platform::WaitForProcessExit(*Handoff, std::chrono::milliseconds(0))) {
        ShowHandoffFailure(Editor.Translate("editor.handoff.program_ended"));
    }
}

void EditorSession::ImplState::AskToReopenInGame(const std::string& ScenePath, std::string Module) {
    Dialog.Error.clear();
    HandoffCandidateScene = ScenePath;
    HandoffCandidateModule = std::move(Module);
    OpenDialog(EditorDialog::Handoff);
}

void EditorSession::ImplState::PickScene(const std::string& ScenePath) {
    std::string Module = ReadSceneRequiredModule(ScenePath);
    if (!Module.empty() && Module != GetActiveGameName()) {
        AskToReopenInGame(ScenePath, std::move(Module));
        return;
    }
    AskAboutUnsaved(agent::WorkLostBy::OpeningAnotherScene, [this, ScenePath] {
        ShowFailure(LoadSceneAndResetSelection(ScenePath));
    });
}

std::vector<std::string> EditorSession::ImplState::ListLoadableScenes() const {
    if (Editor.RuntimePtr == nullptr) {
        return {};
    }
    const platform::VirtualFileSystem& Vfs = Editor.RuntimePtr->GetVfs();
    std::vector<std::string> Scenes;
    for (const std::string_view Directory :
         {"engine://scenes", "game://scenes", "engine://local/scenes", "game://local/scenes"}) {
        for (std::string& ScenePath : Vfs.ListFiles(Directory, SceneFileSuffix, true)) {
            Scenes.push_back(std::move(ScenePath));
        }
    }
    return Scenes;
}

std::vector<DialogChoice> EditorSession::ImplState::ListSceneChoices() {
    const platform::VirtualFileSystem& Vfs = Editor.RuntimePtr->GetVfs();
    const std::string EngineGroup = Editor.Translate("editor.dialog.group_engine");
    const std::string GameGroup = Editor.Translate("editor.dialog.group_game");
    // The picture is what the scene's own camera sees when it opens.
    const auto MakeChoice = [&](const std::string& Path, const std::string& Scene, const std::string& File) {
        std::optional<u64> ContentHash;
        if (const core::Result<std::string> Text = Vfs.ReadText(File)) {
            ContentHash = core::HashString64(*Text);
        }
        return DialogChoice{
            .Label = Path,
            .Tile = DialogTile{
                .Group = Scene.starts_with("engine://") ? EngineGroup : GameGroup,
                .Name = DescribeFileName(Scene),
                .Picture = {
                    .Name = Path,
                    .ContentHash = ContentHash,
                    .Scene = Scene,
                    .Command = "render_capture",
                },
            },
        };
    };
    std::vector<DialogChoice> Choices;
    for (const std::string& Path : ListLoadableScenes()) {
        DialogChoice Choice = MakeChoice(Path, Path, Path);
        if (Path == Editor.RuntimePtr->GetLoadedScenePath()) {
            Choice.Tile.Name = Editor.Translate("editor.dialog.open_scene", {{"name", Choice.Tile.Name}});
        }
        Choice.Run = [this, Path] {
            PickScene(Path);
        };
        Choices.push_back(std::move(Choice));
    }
    for (const GameProjectScene& Other : ListOtherProjectScenes()) {
        DialogChoice Choice =
            MakeChoice(std::format("{}: {}", Other.Project, Other.ScenePath), Other.ScenePath, Other.FilePath);
        // Only its own program can render it.
        if (const core::Result<std::filesystem::path> Program = FindHandoffExecutable(Other.Project)) {
            Choice.Tile.Picture.OtherExecutable = platform::PathToUtf8(*Program);
        } else {
            Choice.Tile.Picture.ContentHash.reset();
        }
        Choice.Run = [this, Other] {
            AskToReopenInGame(Other.ScenePath, Other.Project);
        };
        Choices.push_back(std::move(Choice));
    }
    std::ranges::stable_partition(Choices, [&GameGroup](const DialogChoice& Choice) {
        return Choice.Tile.Group == GameGroup;
    });
    return Choices;
}

void EditorSession::ImplState::SwapGameCodeIfBuilt() {
    if (ChatPanel == nullptr || !ChatPanel->IsSwapReady()) {
        return;
    }
    if (ChatPanel->SwapGameCode()) {
        ShowDefaultEditorGuides(*Editor.RuntimePtr);
    }
}

bool EditorSession::ImplState::IsSelectionOfReloadedScene() const {
    const runtime::Runtime& Engine = *Editor.RuntimePtr;
    return Engine.GetSceneGeneration() != SelectedInGeneration &&
        Engine.GetSceneEdits().GetOpening() == SelectedInOpening;
}

// The world was made again: entities keep their uuids, not their ids.
void EditorSession::ImplState::KeepSelectionOfReloadedScene() {
    if (IsSelectionOfReloadedScene()) {
        SelectIds(SelectedIds);
        SelectedInGeneration = Editor.RuntimePtr->GetSceneGeneration();
    }
}

void EditorSession::ImplState::RememberSelection() {
    if (IsSelectionOfReloadedScene()) {
        return;
    }
    const runtime::Runtime& Engine = *Editor.RuntimePtr;
    SelectedIds = ListSelectedIds();
    SelectedInGeneration = Engine.GetSceneGeneration();
    SelectedInOpening = Engine.GetSceneEdits().GetOpening();
}

std::vector<core::Uuid> EditorSession::ImplState::ListSelectedIds() {
    const world::World& World = Editor.RuntimePtr->GetWorld();
    Editor.Selection.ForgetDead(World);
    std::vector<core::Uuid> Ids;
    for (const world::EntityId Entity : Editor.Selection.GetAll()) {
        Ids.push_back(World.GetUuid(Entity));
    }
    return Ids;
}

void EditorSession::ImplState::SelectIds(std::span<const core::Uuid> Ids) {
    Editor.Selection.Clear();
    for (const core::Uuid& Id : Ids) {
        if (const world::EntityId Entity = Editor.RuntimePtr->GetWorld().FindEntityByUuid(Id); Entity.IsValid()) {
            Editor.Selection.Add(Entity);
        }
    }
}

core::Result<void> EditorSession::ImplState::LoadSceneAndResetSelection(std::string_view Path) {
    if (Editor.RuntimePtr == nullptr) {
        return core::Fail(core::ErrorCode::Refused, "Editor session is not attached to a Runtime");
    }
    const std::string PathCopy(Path);
    if (PathCopy.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, Editor.Translate("editor.status.no_scene_path"));
    }
    if (core::Result<core::Json> Loaded = Editor.InvokeAsPerson("scene_load", {{"path", PathCopy}}); !Loaded) {
        return core::Fail(core::ErrorCode::InvalidData, std::move(Loaded).error().Message);
    }
    ShowOpenedScene(PathCopy);
    return {};
}

void EditorSession::ImplState::ShowOpenedScene(const std::string& Path) {
    PauseIfEditorStart();
    Editor.Selection.Clear();
    Outliner.SelectFirstEntity(true);
    Editor.StatusBanner = Editor.Translate("editor.status.loaded", {{"path", Path}});
    if (Editor.RuntimePtr->IsSceneGameModuleMismatched()) {
        Editor.StatusBanner = Editor.Translate(
            "editor.status.loaded_without_module",
            {{"path", Path}, {"module", Editor.RuntimePtr->GetWorld().GetRequiredGameModule()}}
        );
    }
}

core::Result<std::string> EditorSession::ImplState::SaveLoadedScene() {
    const std::string& Path = Editor.RuntimePtr->GetLoadedScenePath();
    if (Path.empty()) {
        return Editor.Translate("editor.status.no_scene_file");
    }
    if (Editor.RuntimePtr->GetVfs().Exists(Path) && Editor.RuntimePtr->GetSceneEdits().IsEmpty() &&
        !std::ranges::contains(Editor.RuntimePtr->GetParticleEffectEdits().ListUnsaved(), Path)) {
        return Editor.Translate("editor.status.scene_unchanged", {{"path", Path}});
    }
    const core::Result<core::Json> Saved = Editor.InvokeAsPerson("scene_save");
    if (!Saved) {
        return core::Fail(Saved.error());
    }
    return DescribeSavedScene(Editor.Shell, Path, *Saved);
}

std::string EditorSession::ImplState::MakeNewScenePath() const {
    const std::string_view Mount = GetNewFileMount();
    std::string Path = std::format("{}://scenes/untitled.scene.json", Mount);
    for (u32 Number = 2; Editor.RuntimePtr->GetVfs().Exists(Path); ++Number) {
        Path = std::format("{}://scenes/untitled_{}.scene.json", Mount, Number);
    }
    return Path;
}

core::Result<void> EditorSession::ImplState::SaveSceneAs(const std::string& Path) {
    const std::string LeftPath = Editor.RuntimePtr->GetLoadedScenePath();
    if (Path == LeftPath) {
        SaveAll();
        return {};
    }
    const core::Result<core::Json> Saved = Editor.InvokeAsPerson("scene_save", {{"path", Path}});
    if (!Saved) {
        return core::Fail(Saved.error());
    }
    if (Editor.RuntimePtr->FindOpenParticleEffect().empty()) {
        Editor.RuntimePtr->ContinueSceneIn(Path, ReadUuids((*Saved)["skipped_uuids"]));
    } else if (core::Result<void> Opened = OpenSavedEffect(LeftPath, Path); !Opened) {
        return Opened;
    }
    SaveAllButTheScene(DescribeSavedScene(Editor.Shell, Path, *Saved));
    return {};
}

// The preview names the effect it plays by its path, so the new file is opened.
core::Result<void> EditorSession::ImplState::OpenSavedEffect(const std::string& LeftPath, const std::string& Path) {
    // The new file has the changes now; the one left behind keeps what it had. No undo step: undo would put the changes
    // back into the file that is no longer open.
    if (std::ranges::contains(Editor.RuntimePtr->GetParticleEffectEdits().ListUnsaved(), LeftPath)) {
        ShowFailure(Editor.RuntimePtr->GetParticleEffectEdits().Reset(LeftPath));
    }
    const runtime::ViewerCameraInfo View = Editor.RuntimePtr->GetViewerCameraInfo();
    if (core::Result<void> Opened = LoadSceneAndResetSelection(Path); !Opened) {
        return Opened;
    }
    if (View.Placed) {
        Editor.RuntimePtr->PlaceViewerCamera(View.Position, View.Rotation);
    }
    return {};
}

void EditorSession::ImplState::SaveAll() {
    if (const core::Result<std::string> Scene = SaveLoadedScene()) {
        SaveAllButTheScene(*Scene);
    } else {
        Editor.StatusBanner = Editor.Translate("editor.status.save_failed", {{"reason", Scene.error().Message}});
    }
}

void EditorSession::ImplState::SaveAllButTheScene(std::string_view SceneText) {
    std::string EffectText;
    for (const std::string& Path : Editor.RuntimePtr->GetParticleEffectEdits().ListUnsaved()) {
        if (const core::Result<core::Json> Saved = Editor.InvokeAsPerson("particle_save", {{"path", Path}}); !Saved) {
            Editor.StatusBanner = Editor.Translate("editor.status.save_failed", {{"reason", Saved.error().Message}});
            return;
        }
        EffectText += std::format(" + '{}'", Path);
    }

    std::string Warning;
    const auto SaveEach = [&](std::string_view Command, const char* Param, const std::vector<std::string>& Names) {
        u32 Count = 0;
        for (const std::string& Name : Names) {
            if (const core::Result<core::Json> Saved = Editor.InvokeAsPerson(Command, {{Param, Name}})) {
                ++Count;
            } else if (Warning.empty()) {
                Warning = std::format("{} ({})", Name, Saved.error().Message);
            }
        }
        return Count;
    };
    const agent::UnsavedWork Work = agent::FindUnsavedWork(*Editor.RuntimePtr, agent::WorkLostBy::Quitting);
    const u32 Tunings = SaveEach("tuning_save", "domain", Work.Tunings);
    const u32 Materials = SaveEach("material_save", "path", Work.Materials);

    ++SavedOperationsCount;
    Editor.StatusBanner = std::format("{}{}", SceneText, EffectText);
    if (Tunings > 0u) {
        Editor.StatusBanner += Editor.Translate("editor.status.saved_tuning", {{"count", Tunings}});
    }
    if (Materials > 0u) {
        Editor.StatusBanner += Editor.Translate("editor.status.saved_materials", {{"count", Materials}});
    }
    if (!Warning.empty()) {
        Editor.StatusBanner += Editor.Translate("editor.status.save_warning", {{"reason", Warning}});
    }
}

}  // namespace plana::editor
