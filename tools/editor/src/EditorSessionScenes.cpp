#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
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

[[nodiscard]] std::string ListSavedPrefabs(const EditorShell& Shell, const core::Json& Saved) {
    std::string Text;
    const core::Json* const Prefabs = Saved.Find("prefabs");
    if (Prefabs == nullptr) {
        return Text;
    }
    for (const core::Json& Prefab : Prefabs->Elements()) {
        const core::Json* const Live = Prefab.Find("live_instances");
        const u32 LiveCount = Live != nullptr ? Live->AsU32().value_or(0u) : 0u;
        Text +=
            Shell.Translate("editor.status.saved_prefab", {{"path", Prefab.StringOr("path")}, {"count", LiveCount}});
    }
    return Text;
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
    const core::Json Root = Editor.RuntimePtr->GetVfs().ReadJson(ScenePath).value_or(core::Json());
    if (Root.IsObject() && Root.Contains("required_game_module") && Root["required_game_module"].IsString()) {
        return *Root["required_game_module"].AsString();
    }
    return {};
}

std::filesystem::path EditorSession::ImplState::ResolveProjectRegistryPath() const {
    if (!Config.ProjectRegistryPath.empty()) {
        return {Config.ProjectRegistryPath};
    }
    return platform::Utf8ToPath(platform::VirtualFileSystem::GetExecutableDirectory()) / "projects.json";
}

core::Result<core::Json> EditorSession::ImplState::ReadProjectRegistry() const {
    const std::filesystem::path RegistryPath = ResolveProjectRegistryPath();
    std::ifstream Stream(RegistryPath, std::ios::binary);
    if (!Stream.is_open()) {
        return core::Fail(
            core::ErrorCode::NotFound,
            Editor.Translate("editor.handoff.no_registry", {{"path", RegistryPath.string()}})
        );
    }
    const std::string Text{std::istreambuf_iterator<char>(Stream), std::istreambuf_iterator<char>()};
    return core::Json::Parse(Text);
}

std::vector<GameProjectScene> EditorSession::ImplState::ListOtherProjectScenes() const {
    return ListRegisteredGameScenes(ReadProjectRegistry().value_or(core::Json()), GetActiveGameName());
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
    PendingHandoff = platform::ProcessLaunchRequest{
        .ExecutablePath = ExePath.string(),
        .Arguments = BuildSceneHandoffArguments(Editor.RuntimePtr->GetConfig(), ScenePath),
    };
    PLANA_LOG_INFO(
        "Scene '{}' needs game module '{}': reopening Editor in '{}'",
        ScenePath,
        Module,
        ExePath.filename().string()
    );
    Editor.StatusBanner = Editor.Translate("editor.handoff.reopening", {{"program", ExePath.filename().string()}});
    Editor.RuntimePtr->GetPlatform().RequestQuit();
    return {};
}

void EditorSession::ImplState::AskToReopenInGame(const std::string& ScenePath, std::string Module) {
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
        const core::Result<std::string> Text = Vfs.ReadText(File);
        return DialogChoice{
            .Label = Path,
            .Tile = DialogTile{
                .Group = Scene.starts_with("engine://") ? EngineGroup : GameGroup,
                .Name = DescribeFileName(Scene),
                .Picture = {
                    .Name = Path,
                    .ContentHash = Text ? std::optional(core::HashString64(*Text)) : std::nullopt,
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
    // The world is made again: entities keep their uuids, not their ids.
    const std::vector<core::Uuid> Selected = ListSelectedIds();
    if (!ChatPanel->SwapGameCode()) {
        return;
    }
    ShowDefaultEditorGuides(*Editor.RuntimePtr);
    SelectIds(Selected);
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
    return Editor.Translate("editor.status.saved", {{"name", std::format("'{}'", Path)}}) +
        ListSavedPrefabs(Editor.Shell, *Saved);
}

std::string EditorSession::ImplState::MakeNewScenePath() const {
    const std::string_view Mount = GetNewFileMount();
    std::string Path = std::format("{}://scenes/untitled.scene.json", Mount);
    for (u32 Number = 2; Editor.RuntimePtr->GetVfs().Exists(Path); ++Number) {
        Path = std::format("{}://scenes/untitled_{}.scene.json", Mount, Number);
    }
    return Path;
}

void EditorSession::ImplState::SaveMaterials() {
    for (const std::string& Path : agent::FindUnsavedWork(*Editor.RuntimePtr, agent::WorkLostBy::Quitting).Materials) {
        Editor.RunAsPerson("material_save", {{"path", Path}});
    }
}

core::Result<void> EditorSession::ImplState::SaveSceneAs(const std::string& Path) {
    const std::string LeftPath = Editor.RuntimePtr->GetLoadedScenePath();
    if (Path == LeftPath) {
        SaveSceneAndModifiedTuning();
        return {};
    }
    const core::Result<core::Json> Saved = Editor.InvokeAsPerson("scene_save", {{"path", Path}});
    if (!Saved) {
        return core::Fail(Saved.error());
    }
    // The new file has the changes now; the one left behind keeps what it had. No undo step: undo would put the changes
    // back into the file that is no longer open.
    if (std::ranges::contains(Editor.RuntimePtr->GetParticleEffectEdits().ListUnsaved(), LeftPath)) {
        ShowFailure(Editor.RuntimePtr->GetParticleEffectEdits().Reset(LeftPath));
    }
    const runtime::ViewerCameraInfo View = Editor.RuntimePtr->GetViewerCameraInfo();
    const std::vector<core::Uuid> Selected = ListSelectedIds();
    if (core::Result<void> Opened = LoadSceneAndResetSelection(Path); !Opened) {
        return Opened;
    }
    if (View.Placed) {
        Editor.RuntimePtr->PlaceViewerCamera(View.Position, View.Rotation);
    }
    SelectIds(Selected);
    Outliner.SelectFirstEntity(false);
    SaveEffectsAndTuning(
        Editor.Translate("editor.status.saved", {{"name", std::format("'{}'", Path)}}) +
        ListSavedPrefabs(Editor.Shell, *Saved)
    );
    return {};
}

void EditorSession::ImplState::SaveSceneAndModifiedTuning() {
    if (const core::Result<std::string> Scene = SaveLoadedScene()) {
        SaveEffectsAndTuning(*Scene);
    } else {
        Editor.StatusBanner = Editor.Translate("editor.status.save_failed", {{"reason", Scene.error().Message}});
    }
}

void EditorSession::ImplState::SaveEffectsAndTuning(std::string_view SceneText) {
    std::string EffectText;
    for (const std::string& Path : Editor.RuntimePtr->GetParticleEffectEdits().ListUnsaved()) {
        if (const core::Result<core::Json> Saved = Editor.InvokeAsPerson("particle_save", {{"path", Path}}); !Saved) {
            Editor.StatusBanner = Editor.Translate("editor.status.save_failed", {{"reason", Saved.error().Message}});
            return;
        }
        EffectText += std::format(" + '{}'", Path);
    }

    std::string TuningWarning;
    u32 SavedTuningCount = 0;
    for (const std::string& Name : agent::FindUnsavedWork(*Editor.RuntimePtr, agent::WorkLostBy::Quitting).Tunings) {
        if (const core::Result<core::Json> Saved = Editor.InvokeAsPerson("tuning_save", {{"domain", Name}})) {
            ++SavedTuningCount;
        } else if (TuningWarning.empty()) {
            TuningWarning = std::format("{} ({})", Name, Saved.error().Message);
        }
    }

    ++SavedOperationsCount;
    Editor.StatusBanner = std::format("{}{}", SceneText, EffectText);
    if (!TuningWarning.empty()) {
        Editor.StatusBanner += Editor.Translate("editor.status.tuning_warning", {{"reason", TuningWarning}});
    } else if (SavedTuningCount > 0) {
        Editor.StatusBanner += Editor.Translate("editor.status.saved_tuning", {{"count", SavedTuningCount}});
    }
}

}  // namespace plana::editor
