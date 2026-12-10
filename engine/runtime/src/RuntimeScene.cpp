// Scene/Tuning file load and save, and Hot Reload of watched files.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <format>
#include <iterator>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "HumanoidRuntimeBridge.h"
#include "RuntimeImpl.h"
#include "plana/core/Assert.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/gameplay/GameModule.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/PrefabAuthoring.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/SceneSerializer.h"

namespace plana::runtime {

bool Runtime::LoadScene(std::string_view LogicalOrPhysicalPath, std::string& OutError) {
    std::string Text;
    if (!Self->Vfs.ReadText(LogicalOrPhysicalPath, Text)) {
        OutError = std::format("scene file not found: '{}'", LogicalOrPhysicalPath);
        return false;
    }
    std::optional<core::Json> ParsedRoot = core::Json::Parse(Text);
    if (!ParsedRoot.has_value()) {
        OutError = std::format("invalid JSON syntax in scene file '{}'", LogicalOrPhysicalPath);
        return false;
    }
    const core::Json& Root = *ParsedRoot;
    return LoadSceneJson(LogicalOrPhysicalPath, Root, std::move(Text), OutError);
}

bool Runtime::LoadSceneJson(
    std::string_view LogicalPath,
    const core::Json& Root,
    std::string Text,
    std::string& OutError
) {
    if (!world::SceneSerializer::FromJson(Self->ActiveWorld, Root, OutError)) {
        return false;
    }

    Self->Physics.ResetSimulationState();
    Self->Animation.ResetState();
    Self->Particles.Clear();
    Self->InputActions.SetActiveContext("Default");
    Self->SceneEdits.Clear();
    Self->Extractor.MotionHistory.Clear();
    Self->Latch.Reset();
    Self->Stepper.Reset();
    Self->Pacer.Reset();
    Self->Recording.StartPending = true;
    if (!Self->WatchedSceneLogicalPath.empty() && Self->WatchedSceneLogicalPath != LogicalPath) {
        Self->Watcher.UnwatchFile(Self->WatchedSceneLogicalPath);
    }
    Self->WatchedSceneLogicalPath = std::string(LogicalPath);
    Self->LastLoadedSceneText = std::move(Text);
    if (Self->Config.EnableHotReload && !LogicalPath.empty()) {
        const std::string Physical = Self->Vfs.ResolveReadPath(LogicalPath);
        if (!Physical.empty()) {
            (void)Self->Watcher.WatchFile(Self->WatchedSceneLogicalPath, Physical);
        }
    }
    if (Self->Config.GameModule != nullptr) {
        gameplay::GameModuleContext GameContext = MakeGameContext();
        Self->Config.GameModule->OnSceneLoaded(GameContext);
    }
    CheckSceneGameModuleRequirement();
    return true;
}

void Runtime::CheckSceneGameModuleRequirement() {
    const std::string& Required = Self->ActiveWorld.GetRequiredGameModule();
    const std::string_view Active =
        (Self->Config.GameModule != nullptr) ? Self->Config.GameModule->GetName() : std::string_view{};
    const bool Mismatch = !Required.empty() && Required != Active;
    if (Mismatch && !Self->SceneGameModuleMismatch) {
        PLANA_LOG_WARN(
            Runtime,
            "Scene '{}' requires game module '{}' but {}; its game-rule interactions are inactive. "
            "Launch the game executable that provides '{}' (see its plana_project.json).",
            Self->ActiveWorld.GetSceneName(),
            Required,
            Active.empty() ? std::string("no game module is attached") : std::format("'{}' is attached", Active),
            Required
        );
    }
    Self->SceneGameModuleMismatch = Mismatch;
}

bool Runtime::SaveScene(
    std::string_view LogicalOrPhysicalPath,
    std::string& OutError,
    std::vector<core::Uuid>* OutSkipped,
    std::vector<world::PrefabPatchBack>* OutPrefabs
) {
    // Start from the loaded scene file as it is on disk now (other edits to it are kept), or from an empty
    // scene with the world's header when nothing was loaded. Never from the live world: its values may have
    // been moved by the simulation.
    core::Json Root;
    const std::string& LoadedPath = Self->WatchedSceneLogicalPath;
    std::string BaseText;
    if (!LoadedPath.empty() && Self->Vfs.ReadText(LoadedPath, BaseText)) {
        Root = core::Json::Parse(BaseText).value_or(core::Json());
        if (!Root.IsObject()) {
            OutError =
                std::format("loaded scene file '{}' is no longer valid JSON; fix or reload it first", LoadedPath);
            return false;
        }
    } else {
        Root = core::Json{
            {"schema_version", world::SceneSerializer::CurrentSchemaVersion},
            {"scene_name", Self->ActiveWorld.GetSceneName()},
            {"entities", core::Json::MakeArray()},
        };
        if (!Self->ActiveWorld.GetRequiredGameModule().empty()) {
            Root["required_game_module"] = Self->ActiveWorld.GetRequiredGameModule();
        }
    }

    // Edits made inside prefab instances go to their prefab files (and from there to every live instance) first.
    world::SceneEditSet SceneOnlyEdits = Self->SceneEdits;
    core::Result<std::vector<world::PrefabPatchBack>> Taken =
        world::TakePrefabPatchBacks(Self->ActiveWorld, Self->Vfs, SceneOnlyEdits);
    if (!Taken) {
        OutError = std::move(Taken).error().Message;
        return false;
    }
    std::vector<world::PrefabPatchBack> Prefabs = *std::move(Taken);
    for (const world::PrefabPatchBack& Patch : Prefabs) {
        if (!Self->Vfs.WriteTextAtomic(Patch.Prefab.GetPath(), core::ToCanonicalJsonText(Patch.NewFile))) {
            OutError = std::format("failed to write prefab file '{}'", Patch.Prefab.GetPath());
            return false;
        }
        if (core::Result<void> Reloaded =
                Self->ActiveWorld.GetPrefabs().Reload(Self->ActiveWorld, Patch.Prefab, Patch.NewFile);
            !Reloaded) {
            OutError = std::move(Reloaded).error().Message;
            return false;
        }
    }
    Self->SceneEdits = std::move(SceneOnlyEdits);

    std::vector<core::Uuid> Skipped;
    Self->SceneEdits.ApplyTo(Root, Skipped);
    if (!Self->Vfs.WriteTextAtomic(LogicalOrPhysicalPath, core::ToCanonicalJsonText(Root))) {
        OutError = std::format("failed to write scene file '{}'", LogicalOrPhysicalPath);
        return false;
    }
    const bool SavedToLoadedFile = !LoadedPath.empty() &&
        (LoadedPath == LogicalOrPhysicalPath ||
         Self->Vfs.ResolveWritePath(LoadedPath) == Self->Vfs.ResolveWritePath(LogicalOrPhysicalPath));
    if (SavedToLoadedFile) {
        Self->SceneEdits.Clear();
    }
    if (OutSkipped != nullptr) {
        *OutSkipped = std::move(Skipped);
    }
    if (OutPrefabs != nullptr) {
        *OutPrefabs = std::move(Prefabs);
    }
    RefreshWatchedSceneAfterWrite(LogicalOrPhysicalPath);
    return true;
}

world::SceneEditSet& Runtime::GetSceneEdits() noexcept {
    return Self->SceneEdits;
}

const world::SceneEditSet& Runtime::GetSceneEdits() const noexcept {
    return Self->SceneEdits;
}

void Runtime::RefreshWatchedSceneAfterWrite(std::string_view LogicalOrPhysicalPath) {
    const bool MatchesWatched = !Self->WatchedSceneLogicalPath.empty() &&
        (Self->WatchedSceneLogicalPath == LogicalOrPhysicalPath ||
         Self->Vfs.ResolveWritePath(Self->WatchedSceneLogicalPath) ==
             Self->Vfs.ResolveWritePath(LogicalOrPhysicalPath));
    if (Self->Config.EnableHotReload && MatchesWatched) {
        (void)Self->Vfs.ReadText(LogicalOrPhysicalPath, Self->LastLoadedSceneText);
        const std::string Physical = Self->Vfs.ResolveReadPath(LogicalOrPhysicalPath);
        if (!Physical.empty()) {
            (void)Self->Watcher.WatchFile(Self->WatchedSceneLogicalPath, Physical);
        }
    }
}

void Runtime::ClearWorldScene(std::string_view NewSceneName) {
    if (!Self->WatchedSceneLogicalPath.empty()) {
        Self->Watcher.UnwatchFile(Self->WatchedSceneLogicalPath);
        Self->WatchedSceneLogicalPath.clear();
    }
    Self->LastLoadedSceneText.clear();
    Self->SceneEdits.Clear();
    Self->Extractor.MotionHistory.Clear();
    Self->Latch.Reset();
    Self->Stepper.Reset();
    Self->Pacer.Reset();
    Self->Recording.StartPending = true;
    Self->ActiveWorld.Clear();
    Self->Physics.ResetSimulationState();
    Self->Animation.ResetState();
    Self->Particles.Clear();
    Self->InputActions.SetActiveContext("Default");
    Self->ActiveWorld.SetSceneName(NewSceneName);
    Self->ActiveWorld.SetRequiredGameModule({});
    Self->SceneGameModuleMismatch = false;
}

bool Runtime::LoadTuning(std::string_view LogicalOrPhysicalPath, std::string& OutError) {
    if (core::Result<void> Loaded = Self->EngineTuning.LoadFromFile(Self->Vfs, LogicalOrPhysicalPath); !Loaded) {
        OutError = std::move(Loaded).error().Message;
        return false;
    }

    if (!Self->WatchedTuningLogicalPath.empty() && Self->WatchedTuningLogicalPath != LogicalOrPhysicalPath) {
        Self->Watcher.UnwatchFile(Self->WatchedTuningLogicalPath);
    }
    Self->WatchedTuningLogicalPath = std::string(LogicalOrPhysicalPath);
    if (Self->Config.EnableHotReload) {
        const std::string Physical = Self->Vfs.ResolveReadPath(LogicalOrPhysicalPath);
        if (!Physical.empty()) {
            (void)Self->Watcher.WatchFile(Self->WatchedTuningLogicalPath, Physical);
        }
    }
    return true;
}

bool Runtime::SaveTuning(std::string_view LogicalOrPhysicalPath, std::string& OutError) {
    if (core::Result<void> Saved = Self->EngineTuning.SaveToFile(Self->Vfs, LogicalOrPhysicalPath); !Saved) {
        OutError = std::move(Saved).error().Message;
        return false;
    }
    const bool MatchesWatched = !Self->WatchedTuningLogicalPath.empty() &&
        (Self->WatchedTuningLogicalPath == LogicalOrPhysicalPath ||
         Self->Vfs.ResolveWritePath(Self->WatchedTuningLogicalPath) ==
             Self->Vfs.ResolveWritePath(LogicalOrPhysicalPath));
    if (Self->Config.EnableHotReload && MatchesWatched) {
        const std::string Physical = Self->Vfs.ResolveReadPath(LogicalOrPhysicalPath);
        if (!Physical.empty()) {
            (void)Self->Watcher.WatchFile(Self->WatchedTuningLogicalPath, Physical);
        }
    }
    return true;
}

void Runtime::WatchShaderSources() {
    Self->ShaderWatcher.Clear();
    const bool Enabled = Self->Config.EnableHotReload &&
        Self->Config.EnableShaderHotReload.value_or(Self->Config.Mode != RuntimeMode::Headless);
    if (!Enabled || !Self->RendererLayer) {
        return;
    }
    const std::filesystem::path ShaderDirectory(Self->RendererLayer->GetShaderDirectory());
    std::error_code Ec;
    if (ShaderDirectory.empty() || !std::filesystem::is_directory(ShaderDirectory, Ec)) {
        return;
    }
    std::vector<std::filesystem::path> Sources;
    for (const auto& Entry : std::filesystem::recursive_directory_iterator(ShaderDirectory, Ec)) {
        if (Entry.is_regular_file(Ec) && Entry.path().extension() == ".slang") {
            Sources.push_back(Entry.path());
        }
    }
    std::ranges::sort(Sources);
    for (const std::filesystem::path& Source : Sources) {
        const std::string Logical =
            "shaders/" + std::filesystem::relative(Source, ShaderDirectory, Ec).generic_string();
        (void)Self->ShaderWatcher.WatchFile(Logical, Source.string());
    }
    PLANA_LOG_INFO(Runtime, "Watching {} shader sources in '{}'", Sources.size(), ShaderDirectory.generic_string());
}

u32 Runtime::PollShaderHotReload() {
    if (Self->ShaderWatcher.GetWatchedCount() == 0u || !Self->RendererLayer) {
        return 0;
    }
    const bool ForceHash = (Self->Config.Mode == RuntimeMode::Headless) || Self->FullReloadRequested;
    const std::vector<platform::WatchedFileEvent> Events = Self->ShaderWatcher.PollChanges(ForceHash);
    if (Events.empty()) {
        return 0;
    }
    // Any change recompiles the whole set: modules import each other, so one file can affect every pipeline.
    const render::ShaderReloadResult Result = Self->RendererLayer->ReloadShaders();
    if (!Result.Success) {
        PLANA_LOG_WARN(
            Runtime,
            "Shader reload after '{}' failed; previous shaders kept:\n{}",
            Events.front().LogicalPath,
            Result.Diagnostics
        );
        return 0;
    }
    ++Self->Stats.ShaderHotReloadsApplied;
    PLANA_LOG_INFO(Runtime, "Live-reloaded shaders after '{}' changed", Events.front().LogicalPath);
    return 1;
}

core::Result<void> Runtime::LoadUiScreen(std::string_view Path) {
    if (Self->Ui == nullptr) {
        return core::Fail(core::ErrorCode::Refused, "this runtime has no UI (no graphics)");
    }
    std::string Text;
    if (!Self->Vfs.ReadText(Path, Text)) {
        return core::Fail(core::ErrorCode::NotFound, std::format("screen file not found: '{}'", Path));
    }
    const std::optional<core::Json> Parsed = core::Json::Parse(Text);
    if (!Parsed.has_value()) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("invalid JSON syntax in screen file '{}'", Path));
    }
    if (core::Result<void> Loaded = Self->Ui->LoadScreen(Path, *Parsed); !Loaded) {
        return Loaded;
    }
    if (Self->Config.EnableHotReload && Self->WatchedUiScreenLogicalPath != Path) {
        if (!Self->WatchedUiScreenLogicalPath.empty()) {
            Self->Watcher.UnwatchFile(Self->WatchedUiScreenLogicalPath);
        }
        Self->WatchedUiScreenLogicalPath = std::string(Path);
        if (const std::string Physical = Self->Vfs.ResolveReadPath(Path); !Physical.empty()) {
            (void)Self->Watcher.WatchFile(Path, Physical);
        }
    }
    return {};
}

u32 Runtime::PollHotReload() {
    if (!Self->Config.EnableHotReload) {
        return 0;
    }

    // Particle effect and prefab files load on first use; watch each one once it has been read.
    std::vector<std::string> FirstReadPaths = Self->Particles.GetEffects().TakeNewlyReadPaths();
    std::ranges::move(Self->ActiveWorld.GetPrefabs().TakeNewlyReadPaths(), std::back_inserter(FirstReadPaths));
    for (const std::string& FirstReadPath : FirstReadPaths) {
        const std::string Physical = Self->Vfs.ResolveReadPath(FirstReadPath);
        if (!Physical.empty()) {
            (void)Self->Watcher.WatchFile(FirstReadPath, Physical);
        }
    }

    const bool ForceHash = (Self->Config.Mode == RuntimeMode::Headless) || Self->FullReloadRequested;
    const std::vector<platform::WatchedFileEvent> Events = Self->Watcher.PollChanges(ForceHash);
    u32 Reloaded = 0;
    for (const platform::WatchedFileEvent& Event : Events) {
        std::optional<core::Json> ParsedText = core::Json::Parse(Event.Content);
        if (!ParsedText.has_value()) {
            PLANA_LOG_WARN(Runtime, "Ignored malformed JSON in '{}'", Event.LogicalPath);
            continue;
        }
        const core::Json& Parsed = *ParsedText;

        std::string Error;
        if (!Self->WatchedSceneLogicalPath.empty() && Event.LogicalPath == Self->WatchedSceneLogicalPath) {
            core::Json PreviousSceneJson;
            const core::Json* PreviousPtr = nullptr;
            if (!Self->LastLoadedSceneText.empty()) {
                if (std::optional<core::Json> Previous = core::Json::Parse(Self->LastLoadedSceneText)) {
                    PreviousSceneJson = std::move(*Previous);
                    PreviousPtr = &PreviousSceneJson;
                }
            }

            if (world::SceneSerializer::HotReloadFromJson(Self->ActiveWorld, Parsed, Error, PreviousPtr)) {
                Self->LastLoadedSceneText = Event.Content;
                ++Reloaded;
                ++Self->Stats.HotReloadEventsApplied;
                PLANA_LOG_INFO(Runtime, "Live-reloaded scene '{}' (rev={})", Event.LogicalPath, Event.Revision);
                CheckSceneGameModuleRequirement();
            } else {
                PLANA_LOG_WARN(Runtime, "Scene reload validation failed for '{}': {}", Event.LogicalPath, Error);
            }
        } else if (
            Self->Ui != nullptr && !Self->WatchedUiScreenLogicalPath.empty() &&
            Event.LogicalPath == Self->WatchedUiScreenLogicalPath
        ) {
            if (const core::Result<void> Screen = Self->Ui->LoadScreen(Event.LogicalPath, Parsed); Screen) {
                ++Reloaded;
                ++Self->Stats.HotReloadEventsApplied;
                PLANA_LOG_INFO(Runtime, "Live-reloaded UI screen '{}' (rev={})", Event.LogicalPath, Event.Revision);
            } else {
                PLANA_LOG_WARN(Runtime, "UI screen reload kept the old screen: {}", Screen.error().Message);
            }
        } else if (!Self->WatchedTuningLogicalPath.empty() && Event.LogicalPath == Self->WatchedTuningLogicalPath) {
            if (const core::Result<void> Applied = Self->EngineTuning.FromJson(Parsed)) {
                ++Reloaded;
                ++Self->Stats.HotReloadEventsApplied;
                PLANA_LOG_INFO(Runtime, "Live-reloaded tuning '{}' (rev={})", Event.LogicalPath, Event.Revision);
            } else {
                PLANA_LOG_WARN(
                    Runtime,
                    "Tuning reload validation failed for '{}': {}",
                    Event.LogicalPath,
                    Applied.error().Message
                );
            }
        } else if (!Self->WatchedManifestLogicalPath.empty() && Event.LogicalPath == Self->WatchedManifestLogicalPath) {
            if (Self->Assets.ReloadManifest(Self->WatchedManifestLogicalPath)) {
                ++Reloaded;
                ++Self->Stats.HotReloadEventsApplied;
                PLANA_LOG_INFO(Runtime, "Live-reloaded cooked asset manifest '{}'", Event.LogicalPath);
            }
        } else if (Self->Particles.GetEffects().Contains(Event.LogicalPath)) {
            if (Self->Particles.GetEffects().FromJson(Event.LogicalPath, Parsed, Error)) {
                ++Reloaded;
                ++Self->Stats.HotReloadEventsApplied;
                PLANA_LOG_INFO(Runtime, "Live-reloaded particle effect '{}'", Event.LogicalPath);
            } else {
                PLANA_LOG_WARN(Runtime, "Particle effect '{}' reload failed: {}", Event.LogicalPath, Error);
            }
        } else if (Self->ActiveWorld.GetPrefabs().Contains(Event.LogicalPath)) {
            if (const core::Result<void> Applied =
                    Self->ActiveWorld.GetPrefabs()
                        .Reload(Self->ActiveWorld, world::PrefabPath(Event.LogicalPath), Parsed)) {
                ++Reloaded;
                ++Self->Stats.HotReloadEventsApplied;
                PLANA_LOG_INFO(Runtime, "Live-reloaded prefab '{}' into its instances", Event.LogicalPath);
            } else {
                PLANA_LOG_WARN(Runtime, "Prefab '{}' reload failed: {}", Event.LogicalPath, Applied.error().Message);
            }
        } else if (
            const world::TuningDomainEntry* Domain = Self->TuningRegistry.FindByConfigPath(Event.LogicalPath);
            Domain != nullptr && Domain->FromJsonFunction
        ) {
            if (const core::Result<void> Applied = Domain->FromJsonFunction(Parsed)) {
                ++Reloaded;
                ++Self->Stats.HotReloadEventsApplied;
                PLANA_LOG_INFO(Runtime, "Live-reloaded '{}' tuning '{}'", Domain->Name, Event.LogicalPath);
            } else {
                PLANA_LOG_WARN(Runtime, "Tuning '{}' reload failed: {}", Domain->Name, Applied.error().Message);
            }
        }
    }
    return Reloaded;
}

}  // namespace plana::runtime
