#include <algorithm>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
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
#include "plana/world/SceneEditSet.h"
#include "plana/world/World.h"

namespace plana::editor {

std::string_view EditorSession::ImplState::GetActiveGameName() const noexcept {
    const gameplay::IGameModule* Module = (RuntimePtr != nullptr) ? RuntimePtr->TryGetGameModule() : nullptr;
    return (Module != nullptr) ? Module->GetName() : std::string_view{};
}

std::string EditorSession::ImplState::ReadSceneRequiredModule(std::string_view ScenePath) const {
    if (RuntimePtr == nullptr) {
        return {};
    }
    const core::Result<std::string> Text = RuntimePtr->GetVfs().ReadText(ScenePath);
    if (!Text) {
        return {};
    }
    const core::Json Root = core::Json::Parse(*Text).value_or(core::Json());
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
            std::format("project registry '{}' not found", RegistryPath.string())
        );
    }
    const std::string Text{std::istreambuf_iterator<char>(Stream), std::istreambuf_iterator<char>()};
    std::string ParseError;
    std::optional<core::Json> Parsed = core::Json::Parse(Text, &ParseError);
    if (!Parsed.has_value()) {
        return core::Fail(core::ErrorCode::InvalidData, std::move(ParseError));
    }
    return *std::move(Parsed);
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
            std::format("no registered game project provides game module '{}'", GameModule)
        );
    }
    std::filesystem::path ExePath = RegistryPath.parent_path() / Executable;
    if (!std::filesystem::exists(ExePath)) {
        return core::Fail(core::ErrorCode::NotFound, std::format("'{}' is not built yet", ExePath.string()));
    }
    return ExePath;
}

core::Result<void> EditorSession::ImplState::RequestSceneHandoff(std::string_view ScenePath) {
    return RequestSceneHandoff(ScenePath, ReadSceneRequiredModule(ScenePath));
}

core::Result<void> EditorSession::ImplState::RequestSceneHandoff(std::string_view ScenePath, std::string_view Module) {
    if (RuntimePtr == nullptr) {
        return core::Fail(core::ErrorCode::Refused, "Editor session is not attached to a Runtime");
    }
    if (Module.empty() || Module == GetActiveGameName()) {
        return core::Fail(
            core::ErrorCode::Refused,
            std::format("'{}' runs in this executable; no handoff needed", ScenePath)
        );
    }
    core::Result<std::filesystem::path> Found = FindHandoffExecutable(Module);
    if (!Found) {
        StatusBanner = std::format("Cannot reopen '{}': {}", ScenePath, Found.error().Message);
        return core::Fail(std::move(Found).error());
    }
    const std::filesystem::path& ExePath = *Found;
    PendingHandoff = platform::ProcessLaunchRequest{
        .ExecutablePath = ExePath.string(),
        .Arguments = BuildSceneHandoffArguments(RuntimePtr->GetConfig(), ScenePath),
    };
    PLANA_LOG_INFO(
        "Scene '{}' needs game module '{}': reopening Editor in '{}'",
        ScenePath,
        Module,
        ExePath.filename().string()
    );
    StatusBanner = std::format("Reopening in {}...", ExePath.filename().string());
    RuntimePtr->GetPlatform().RequestQuit();
    return {};
}

void EditorSession::ImplState::PickSceneFromMenu(const std::string& ScenePath) {
    std::string Module = ReadSceneRequiredModule(ScenePath);
    if (!Module.empty() && Module != GetActiveGameName()) {
        HandoffCandidateScene = ScenePath;
        HandoffCandidateModule = std::move(Module);
        OpenDialog(EditorDialog::Handoff);
        return;
    }
    AskAboutUnsaved(false, [this, ScenePath] {
        (void)LoadSceneAndResetSelection(ScenePath);
    });
}

void EditorSession::ImplState::SetScenePathText(std::string_view PathText) noexcept {
    ScenePathBuffer.fill('\0');
    const usize CopyLength = std::min(PathText.size(), ScenePathBuffer.size() - 1u);
    if (CopyLength > 0) {
        std::memcpy(ScenePathBuffer.data(), PathText.data(), CopyLength);
    }
}

std::vector<std::string> EditorSession::ImplState::ListLoadableScenes() const {
    if (RuntimePtr == nullptr) {
        return {};
    }
    const platform::VirtualFileSystem& Vfs = RuntimePtr->GetVfs();
    std::vector<std::string> Scenes;
    for (const std::string_view Directory :
         {"engine://scenes", "game://scenes", "engine://local/scenes", "game://local/scenes"}) {
        for (std::string& ScenePath : Vfs.ListFiles(Directory, ".scene.json", true)) {
            Scenes.push_back(std::move(ScenePath));
        }
    }
    return Scenes;
}

void EditorSession::ImplState::SwapGameCodeIfBuilt() {
    if (ChatPanel == nullptr || !ChatPanel->IsSwapReady()) {
        return;
    }
    // The world is made again: entities keep their uuids, not their ids, and tuning comes from its files.
    const world::World& World = RuntimePtr->GetWorld();
    Selection.ForgetDead(World);
    std::vector<core::Uuid> Selected;
    for (const world::EntityId Entity : Selection.GetAll()) {
        Selected.push_back(World.GetUuid(Entity));
    }
    std::vector<std::string> Unsaved;
    Unsaved.reserve(DirtyTuningDomains.size());
    for (const std::string& Domain : DirtyTuningDomains) {
        Unsaved.push_back(std::format("unsaved tuning '{}'", Domain));
    }
    if (!ChatPanel->SwapGameCode(std::move(Unsaved))) {
        return;
    }
    DirtyTuningDomains.clear();
    ShowDefaultEditorGuides(*RuntimePtr);
    Selection.Clear();
    for (const core::Uuid& Id : Selected) {
        Selection.Add(World.FindEntityByUuid(Id));
    }
}

core::Result<void> EditorSession::ImplState::LoadSceneAndResetSelection(std::string_view Path) {
    if (RuntimePtr == nullptr) {
        return core::Fail(core::ErrorCode::Refused, "Editor session is not attached to a Runtime");
    }
    const std::string PathCopy(Path);
    if (PathCopy.empty()) {
        StatusBanner = "Load failed: Scene path is empty";
        return core::Fail(core::ErrorCode::InvalidData, "Scene path is empty");
    }
    if (core::Result<core::Json> Loaded = InvokeAsPerson("scene_load", {{"path", PathCopy}}); !Loaded) {
        StatusBanner = std::format("Load failed: {}", Loaded.error().Message);
        return core::Fail(core::ErrorCode::InvalidData, std::move(Loaded).error().Message);
    }
    ShowOpenedScene(PathCopy);
    return {};
}

void EditorSession::ImplState::ShowOpenedScene(const std::string& Path) {
    PauseIfEditorStart();
    SetScenePathText(Path);
    Selection.Clear();
    InitialSelectionDone = false;
    StatusBanner = std::format("Loaded '{}'", Path);
    if (RuntimePtr->IsSceneGameModuleMismatched()) {
        StatusBanner = std::format(
            "Loaded '{}' without its game module '{}': open it from that game's executable (run_plana menu [1])",
            Path,
            RuntimePtr->GetWorld().GetRequiredGameModule()
        );
    }
}

core::Result<void> EditorSession::ImplState::SaveSceneOrEdits(bool& OutSceneWritten, std::string& OutPrefabText) {
    OutSceneWritten = false;
    const std::string Path(ScenePathBuffer.data());
    if (Path.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, "Scene path is empty");
    }
    const bool IsLoadedFile = Path == RuntimePtr->GetLoadedScenePath();
    if (IsLoadedFile && RuntimePtr->GetVfs().Exists(Path) && RuntimePtr->GetSceneEdits().IsEmpty() &&
        !std::ranges::contains(RuntimePtr->ListUnsavedParticleEffects(), Path)) {
        return {};
    }
    core::Result<core::Json> Saved =
        InvokeAsPerson("scene_save", IsLoadedFile ? core::Json::MakeObject() : core::Json{{"path", Path}});
    if (!Saved) {
        return core::Fail(std::move(Saved).error());
    }
    for (const core::Json& Prefab : (*Saved)["prefabs"].Elements()) {
        const core::Json* const Live = Prefab.Find("live_instances");
        const u32 LiveCount = Live != nullptr ? Live->AsU32().value_or(0u) : 0u;
        OutPrefabText += std::format(
            " + prefab '{}' ({} live instance{})",
            Prefab.StringOr("path"),
            LiveCount,
            LiveCount == 1u ? "" : "s"
        );
    }
    OutSceneWritten = true;
    return {};
}

bool EditorSession::ImplState::SaveSceneAndModifiedTuning() {
    if (RuntimePtr == nullptr) {
        return false;
    }
    bool SceneWritten = false;
    std::string PrefabText;
    if (const core::Result<void> Saved = SaveSceneOrEdits(SceneWritten, PrefabText); !Saved) {
        StatusBanner = std::format("Save failed: {}", Saved.error().Message);
        return false;
    }
    std::string EffectText;
    for (const std::string& Path : RuntimePtr->ListUnsavedParticleEffects()) {
        if (const core::Result<core::Json> Saved = InvokeAsPerson("particle_save", {{"path", Path}}); !Saved) {
            StatusBanner = std::format("Save failed: {}", Saved.error().Message);
            return false;
        }
        EffectText += std::format(" + '{}'", Path);
    }

    std::string TuningWarning;
    u32 SavedTuningCount = 0;
    for (const world::TuningSlot& Slot : RuntimePtr->GetWorld().GetTunings()) {
        const std::string Name(Slot.Name);
        if (!DirtyTuningDomains.contains(Name)) {
            continue;
        }
        if (const core::Result<core::Json> Saved = InvokeAsPerson("tuning_save", {{"domain", Name}})) {
            DirtyTuningDomains.erase(Name);
            ++SavedTuningCount;
        } else if (TuningWarning.empty()) {
            TuningWarning = std::format("{} ({})", Name, Saved.error().Message);
        }
    }

    ++SavedOperationsCount;
    const std::string SceneText = SceneWritten
        ? std::format("Saved '{}'{}{}", ScenePathBuffer.data(), PrefabText, EffectText)
        : std::format("Scene '{}' unchanged{}", ScenePathBuffer.data(), EffectText);
    if (!TuningWarning.empty()) {
        StatusBanner = std::format("{} (tuning warning: {})", SceneText, TuningWarning);
    } else if (SavedTuningCount > 0) {
        StatusBanner = std::format("{} + {} tuning file(s)", SceneText, SavedTuningCount);
    } else {
        StatusBanner = SceneText;
    }
    return true;
}

}  // namespace plana::editor
