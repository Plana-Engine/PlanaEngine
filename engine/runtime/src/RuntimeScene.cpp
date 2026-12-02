// Scene/Tuning file load and save, and Hot Reload of watched files.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <format>
#include <nlohmann/json.hpp>
#include <thread>

#include "HumanoidRuntimeBridge.h"
#include "plana/core/Assert.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/SceneSerializer.h"

namespace plana::runtime {

bool Runtime::LoadScene(std::string_view LogicalOrPhysicalPath, std::string& OutError) {
    if (!world::SceneSerializer::LoadSceneFile(ActiveWorld, Vfs, LogicalOrPhysicalPath, OutError)) {
        return false;
    }

    Physics.ResetSimulationState();
    Anim.ResetState();
    InputActions.SetActiveContext("Default");
    SetSceneMode(render::DemoSceneKind::WorldScene);
    PrevObjectTransforms.clear();
    PrevEntityBonePalettes.clear();
    PrevEntityMorphWeights.clear();
    Latch.Reset();
    Stepper.Reset();
    if (!WatchedSceneLogicalPath.empty() && WatchedSceneLogicalPath != LogicalOrPhysicalPath) {
        Watcher.UnwatchFile(WatchedSceneLogicalPath);
    }
    WatchedSceneLogicalPath = std::string(LogicalOrPhysicalPath);
    (void)Vfs.ReadText(LogicalOrPhysicalPath, LastLoadedSceneText);
    if (Config.EnableHotReload) {
        const std::string Physical = Vfs.ResolveReadPath(LogicalOrPhysicalPath);
        if (!Physical.empty()) {
            (void)Watcher.WatchFile(WatchedSceneLogicalPath, Physical);
        }
    }
    if (Config.GameModule != nullptr) {
        gameplay::GameModuleContext GameCtx = MakeGameContext();
        Config.GameModule->OnSceneLoaded(GameCtx);
    }
    CheckSceneGameModuleRequirement();
    return true;
}

void Runtime::CheckSceneGameModuleRequirement() {
    const std::string& Required = ActiveWorld.GetRequiredGameModule();
    const std::string_view Active = (Config.GameModule != nullptr) ? Config.GameModule->GetName() : std::string_view{};
    const bool Mismatch = !Required.empty() && Required != Active;
    if (Mismatch && !SceneGameModuleMismatch) {
        PLANA_LOG_WARN(
            "Runtime",
            "Scene '{}' requires game module '{}' but {}; its game-rule interactions are inactive. "
            "Launch the game executable that provides '{}' (see its plana_project.json).",
            ActiveWorld.GetSceneName(),
            Required,
            Active.empty() ? std::string("no game module is attached") : std::format("'{}' is attached", Active),
            Required
        );
    }
    SceneGameModuleMismatch = Mismatch;
}

bool Runtime::SaveScene(std::string_view LogicalOrPhysicalPath, std::string& OutError) {
    if (!world::SceneSerializer::SaveSceneFile(ActiveWorld, Vfs, LogicalOrPhysicalPath, OutError)) {
        return false;
    }
    RefreshWatchedSceneAfterWrite(LogicalOrPhysicalPath);
    return true;
}

bool Runtime::PatchScene(
    std::string_view LogicalOrPhysicalPath,
    std::span<const world::SceneFieldEdit> Edits,
    std::string& OutError
) {
    if (!world::SceneSerializer::PatchSceneFile(ActiveWorld, Vfs, LogicalOrPhysicalPath, Edits, OutError)) {
        return false;
    }
    RefreshWatchedSceneAfterWrite(LogicalOrPhysicalPath);
    return true;
}

void Runtime::RefreshWatchedSceneAfterWrite(std::string_view LogicalOrPhysicalPath) {
    const bool MatchesWatched = !WatchedSceneLogicalPath.empty() &&
        (WatchedSceneLogicalPath == LogicalOrPhysicalPath ||
         Vfs.ResolveWritePath(WatchedSceneLogicalPath) == Vfs.ResolveWritePath(LogicalOrPhysicalPath));
    if (Config.EnableHotReload && MatchesWatched) {
        (void)Vfs.ReadText(LogicalOrPhysicalPath, LastLoadedSceneText);
        const std::string Physical = Vfs.ResolveReadPath(LogicalOrPhysicalPath);
        if (!Physical.empty()) {
            (void)Watcher.WatchFile(WatchedSceneLogicalPath, Physical);
        }
    }
}

void Runtime::ClearWorldScene(std::string_view NewSceneName) {
    if (!WatchedSceneLogicalPath.empty()) {
        Watcher.UnwatchFile(WatchedSceneLogicalPath);
        WatchedSceneLogicalPath.clear();
    }
    LastLoadedSceneText.clear();
    PrevObjectTransforms.clear();
    PrevEntityBonePalettes.clear();
    PrevEntityMorphWeights.clear();
    Latch.Reset();
    Stepper.Reset();
    ActiveWorld.Clear();
    Physics.ResetSimulationState();
    Anim.ResetState();
    InputActions.SetActiveContext("Default");
    ActiveWorld.SetSceneName(NewSceneName);
    ActiveWorld.SetRequiredGameModule({});
    SceneGameModuleMismatch = false;
    SetSceneMode(render::DemoSceneKind::WorldScene);
}

bool Runtime::LoadTuning(std::string_view LogicalOrPhysicalPath, std::string& OutError) {
    if (!Tuning.LoadFromFile(Vfs, LogicalOrPhysicalPath, OutError)) {
        return false;
    }

    if (!WatchedTuningLogicalPath.empty() && WatchedTuningLogicalPath != LogicalOrPhysicalPath) {
        Watcher.UnwatchFile(WatchedTuningLogicalPath);
    }
    WatchedTuningLogicalPath = std::string(LogicalOrPhysicalPath);
    if (Config.EnableHotReload) {
        const std::string Physical = Vfs.ResolveReadPath(LogicalOrPhysicalPath);
        if (!Physical.empty()) {
            (void)Watcher.WatchFile(WatchedTuningLogicalPath, Physical);
        }
    }
    return true;
}

bool Runtime::SaveTuning(std::string_view LogicalOrPhysicalPath, std::string& OutError) {
    if (!Tuning.SaveToFile(Vfs, LogicalOrPhysicalPath, OutError)) {
        return false;
    }
    const bool MatchesWatched = !WatchedTuningLogicalPath.empty() &&
        (WatchedTuningLogicalPath == LogicalOrPhysicalPath ||
         Vfs.ResolveWritePath(WatchedTuningLogicalPath) == Vfs.ResolveWritePath(LogicalOrPhysicalPath));
    if (Config.EnableHotReload && MatchesWatched) {
        const std::string Physical = Vfs.ResolveReadPath(LogicalOrPhysicalPath);
        if (!Physical.empty()) {
            (void)Watcher.WatchFile(WatchedTuningLogicalPath, Physical);
        }
    }
    return true;
}

u32 Runtime::PollHotReload() {
    if (!Config.EnableHotReload) {
        return 0;
    }

    const bool ForceHash = (Config.Mode == RuntimeMode::Headless);
    const std::vector<platform::WatchedFileEvent> Events = Watcher.PollChanges(ForceHash);
    u32 Reloaded = 0;
    for (const platform::WatchedFileEvent& Event : Events) {
        const nlohmann::json Parsed = nlohmann::json::parse(Event.Content, nullptr, false, true);
        if (Parsed.is_discarded()) {
            PLANA_LOG_WARN("HotReload", "Ignored malformed JSON in '{}'", Event.LogicalPath);
            continue;
        }

        std::string Error;
        if (!WatchedSceneLogicalPath.empty() && Event.LogicalPath == WatchedSceneLogicalPath) {
            nlohmann::json PrevSceneJson;
            const nlohmann::json* PrevPtr = nullptr;
            if (!LastLoadedSceneText.empty()) {
                PrevSceneJson = nlohmann::json::parse(LastLoadedSceneText, nullptr, false, true);
                if (!PrevSceneJson.is_discarded()) {
                    PrevPtr = &PrevSceneJson;
                }
            }

            if (world::SceneSerializer::HotReloadFromJson(ActiveWorld, Parsed, Error, PrevPtr)) {
                LastLoadedSceneText = Event.Content;
                ++Reloaded;
                ++Stats.HotReloadEventsApplied;
                PLANA_LOG_INFO("HotReload", "Live-reloaded scene '{}' (rev={})", Event.LogicalPath, Event.Revision);
                CheckSceneGameModuleRequirement();
            } else {
                PLANA_LOG_WARN("HotReload", "Scene reload validation failed for '{}': {}", Event.LogicalPath, Error);
            }
        } else if (!WatchedTuningLogicalPath.empty() && Event.LogicalPath == WatchedTuningLogicalPath) {
            if (Tuning.LoadFromJson(Parsed, Error)) {
                ++Reloaded;
                ++Stats.HotReloadEventsApplied;
                PLANA_LOG_INFO("HotReload", "Live-reloaded tuning '{}' (rev={})", Event.LogicalPath, Event.Revision);
            } else {
                PLANA_LOG_WARN("HotReload", "Tuning reload validation failed for '{}': {}", Event.LogicalPath, Error);
            }
        } else if (!WatchedManifestLogicalPath.empty() && Event.LogicalPath == WatchedManifestLogicalPath) {
            if (Assets.ReloadManifest(WatchedManifestLogicalPath)) {
                ++Reloaded;
                ++Stats.HotReloadEventsApplied;
                PLANA_LOG_INFO("HotReload", "Live-reloaded cooked asset manifest '{}'", Event.LogicalPath);
            }
        } else if (
            const world::TuningDomainEntry* Domain = TuningRegistry.FindByConfigPath(Event.LogicalPath);
            Domain != nullptr && Domain->LoadFromJsonFn
        ) {
            if (Domain->LoadFromJsonFn(Parsed, Error)) {
                ++Reloaded;
                ++Stats.HotReloadEventsApplied;
                PLANA_LOG_INFO("HotReload", "Live-reloaded '{}' tuning '{}'", Domain->Name, Event.LogicalPath);
            } else {
                PLANA_LOG_WARN("HotReload", "Tuning '{}' reload failed: {}", Domain->Name, Error);
            }
        }
    }
    return Reloaded;
}

}  // namespace plana::runtime
