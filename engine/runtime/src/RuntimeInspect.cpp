#include <array>
#include <optional>
#include <span>
#include <string_view>
#include <utility>

#include "RuntimeImpl.h"
#include "plana/core/Json.h"
#include "plana/gameplay/CameraRig.h"
#include "plana/gameplay/GameModule.h"
#include "plana/platform/Process.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/AudioClock.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace plana::runtime {

namespace {

constexpr std::array<std::string_view, 19> EngineStateNames = {
    "runtime", "world", "render", "rhi",        "platform", "jobs",        "vfs",   "watcher", "asset", "hot_reload",
    "physics", "anim",  "input",  "camera_rig", "game",     "multiplayer", "audio", "systems", "ui",
};

}  // namespace

std::span<const std::string_view> Runtime::GetSubsystemNames() noexcept {
    return EngineStateNames;
}

core::Json Runtime::Impl::InspectSelf() const {
    return core::Json{
        {"Subsystem", "plana::runtime::Runtime"},
        {"InstanceName", Config.InstanceName},
        {"Initialized", Initialized},
        {"Mode", Config.Mode == RuntimeMode::Headless ? "Headless" : "Window"},
        {"GraphicsActive", Owner.IsGraphicsActive()},
        {"FixedTickHz", Config.Project.FixedTickHz},
        {"FixedTimestepSec", Config.GetFixedTimestepSec()},
        {"SimulationPaused", SimulationPaused},
        {"PlayStarted", PlayStart.Started},
        {"GamePaused", Owner.IsGamePaused()},
        {"PlaySpeed", PlaySpeed},
        {"SceneLoading",
         {
             {"Stage", core::EnumName(SceneLoading.Stage)},
             {"Assets", SceneLoading.Assets.GetCount()},
             {"LoadedAssets", SceneLoading.Assets.GetLoadedCount()},
         }},
        {"Rewind",
         {
             {"LengthSec", Owner.GetRewindTimeline().LengthSec},
             {"TimeSec", Owner.GetRewindTimeline().CurrentSec},
             {"Seeking", Owner.GetRewindTimeline().Seeking},
         }},
        {"ViewerCamera",
         {
             {"Enabled", ViewerCamera.Enabled},
             {"Placed", ViewerCamera.Placed},
             {"Position",
              core::Json::MakeArray(
                  {ViewerCamera.Pose.Position.X, ViewerCamera.Pose.Position.Y, ViewerCamera.Pose.Position.Z}
              )},
         }},
        {"RandomSeed", ActiveWorld.GetRandomSeed()},
        {"AgentIpcPortConfigured", Config.AgentIpcPort},
        {"Stats",
         {
             {"FramesExecuted", Stats.FramesExecuted},
             {"TimingWarmupFrames", Config.TimingWarmupFrames},
             {"SimTicksExecuted", SimTick},
             {"HotReloadEventsApplied", Stats.HotReloadEventsApplied},
             {"ShaderHotReloadsApplied", Stats.ShaderHotReloadsApplied},
             {"ShaderFilesWatched", ShaderWatcher.GetWatchedCount()},
         }},
    };
}

core::Json Runtime::Impl::InspectHotReload() const {
    core::Json Failed = core::Json::MakeArray();
    for (const auto& [Path, Message] : FileProblems) {
        Failed.PushBack({{"Path", Path}, {"Error", Message}});
    }
    return core::Json{
        {"Failed", std::move(Failed)},
        {"AssetCooking", GameRecooker != nullptr ? GameRecooker->Inspect() : core::Json()},
        {"EngineAssetCooking", EngineRecooker != nullptr ? EngineRecooker->Inspect() : core::Json()},
    };
}

core::Json Runtime::Impl::InspectGame() const {
    const gameplay::IGameModule* const Module = GameModule;
    core::Json Game{
        {"Active", Module != nullptr ? std::string(Module->GetName()) : std::string{}},
        {"SceneRequired", ActiveWorld.GetRequiredGameModule()},
        {"SceneMismatch", SceneGameModuleMismatch},
        {"GameState", core::Json{}},
    };
    if (const auto* States = ActiveWorld.TryGetResource<gameplay::GameStateResource>()) {
        Game["GameState"] = std::string(States->Current.GetText());
        Game["GamePause"] = std::string(States->Pause.GetText());
        Game["InitialGameState"] = std::string(States->Initial.GetText());
    }
    return Game;
}

core::Json Runtime::Impl::InspectAudio() const {
    core::Json State = Audio.Inspect();
    State["SoundVoices"] = Sounds.Inspect();
    State["Weather"] = WeatherPlayer.Inspect();
    if (const auto* Clock = ActiveWorld.TryGetResource<world::AudioClock>()) {
        State["Clock"] = {
            {"Frames", Clock->Frames},
            {"SampleRate", Clock->SampleRate},
            {"Seconds", Clock->GetSec()},
        };
    }
    return State;
}

std::optional<core::Json> Runtime::InspectSubsystem(std::string_view Name) const {
    if (Name == "runtime") {
        return Self->InspectSelf();
    }
    if (Name == "world") {
        return Self->ActiveWorld.Inspect();
    }
    if (Name == "render") {
        return Self->RendererLayer != nullptr
            ? Self->RendererLayer->Inspect()
            : core::Json{{"Subsystem", "plana::render::Renderer"}, {"Initialized", false}};
    }
    if (Name == "rhi") {
        return Self->RendererLayer != nullptr ? Self->RendererLayer->GetDevice().Inspect()
                                              : core::Json{{"Subsystem", "plana::rhi::Device"}, {"Initialized", false}};
    }
    if (Name == "platform") {
        return Self->PlatformLayer.Inspect();
    }
    if (Name == "jobs") {
        return core::Json{{"Frame", Self->Jobs.Inspect()}, {"Background", Self->BackgroundJobs.Inspect()}};
    }
    if (Name == "vfs") {
        return Self->Vfs.Inspect();
    }
    if (Name == "watcher") {
        return Self->Watcher.Inspect();
    }
    if (Name == "asset") {
        return Self->Assets.Inspect();
    }
    if (Name == "hot_reload") {
        return Self->InspectHotReload();
    }
    if (Name == "physics") {
        return Self->Physics.Inspect(Self->ActiveWorld);
    }
    if (Name == "anim") {
        return Self->Animation.Inspect(Self->ActiveWorld);
    }
    if (Name == "input") {
        return Self->InputActions[0].InspectLastResolved();
    }
    if (Name == "systems") {
        return Self->Systems.Inspect();
    }
    if (Name == "camera_rig") {
        return gameplay::InspectCameraRigs(Self->ActiveWorld);
    }
    if (Name == "game") {
        return Self->InspectGame();
    }
    if (Name == "multiplayer") {
        return Self->InspectMultiplayer();
    }
    if (Name == "ui") {
        return Self->Ui != nullptr ? Self->Ui->Inspect()
                                   : core::Json{{"Subsystem", "plana::ui::UiWorld"}, {"Initialized", false}};
    }
    if (Name == "audio") {
        return Self->InspectAudio();
    }
    return std::nullopt;
}

core::Json Runtime::InspectEntityEngineState(world::EntityId Entity) const {
    return core::Json{
        {"Physics", Self->Physics.InspectEntity(Self->ActiveWorld, Entity)},
        {"Anim", Self->Animation.InspectEntity(Self->ActiveWorld, Entity)},
    };
}

core::Result<void> Runtime::EditEntityComponents(
    world::EntityId Entity,
    const core::Json& Components,
    core::FieldFilter Filter
) {
    if (core::Result<void> Applied = Self->ActiveWorld.ApplyEntityComponentsJson(Entity, Components, Filter);
        !Applied) {
        return Applied;
    }
    if (Components.Contains(world::TransformComponent::DescribeType().Name)) {
        physics::TeleportToEditedTransform(Self->ActiveWorld, Entity);
    }
    Self->ActiveWorld.SyncTransforms();
    return {};
}

core::Json Runtime::Impl::BuildGpuTimingsJson() const {
    if (!Owner.IsGraphicsActive()) {
        return core::Json{{"GraphicsActive", false}};
    }
    const rhi::Device& Device = RendererLayer->GetDevice();
    const render::RenderFrameStats& RStats = RendererLayer->GetLastFrameStats();
    core::Json PassesArray = core::Json::MakeArray();
    for (const rhi::GpuPassTiming& Pass : Device.GetLastGpuPassTimings()) {
        PassesArray.PushBack({
            {"Name", Pass.Name},
            {"DurationMs", Pass.DurationMs},
        });
    }
    return core::Json{
        {"GraphicsActive", true},
        {"TimestampsSupported", Device.GetProperties().SupportsTimestampQueries},
        {"FrameTimeMs", Device.GetLastGpuFrameTimeMs()},
        {"DrawCalls", RStats.DrawCalls},
        {"InstancesSubmitted", RStats.InstancesSubmitted},
        {"ShadowCascadesRendered", RStats.ShadowCascadesRendered},
        {"TrianglesSubmitted", RStats.TrianglesSubmitted},
        {"DebugLinesSubmitted", RStats.DebugLinesSubmitted},
        {"OverlayDrawCalls", RStats.OverlayDrawCalls},
        {"UploadedAssetBytes", RStats.UploadedAssetBytes},
        {"Passes", std::move(PassesArray)},
    };
}

core::Json Runtime::Impl::BuildMemoryJson() const {
    constexpr f64 BytesPerMegabyte = 1024.0 * 1024.0;
    core::Json Memory = core::Json::MakeObject();
    if (const std::optional<u64> Process = platform::TryGetProcessMemoryBytes(); Process.has_value()) {
        Memory["ProcessMb"] = static_cast<f64>(*Process) / BytesPerMegabyte;
    }
    if (Owner.IsGraphicsActive()) {
        const rhi::GpuMemoryStats Gpu = RendererLayer->GetDevice().GetMemoryStats();
        Memory["GpuUsedMb"] = static_cast<f64>(Gpu.UsedBytes) / BytesPerMegabyte;
        Memory["GpuReservedMb"] = static_cast<f64>(Gpu.ReservedBytes) / BytesPerMegabyte;
        Memory["VideoMemoryUsedMb"] = static_cast<f64>(Gpu.VideoMemoryUsedBytes) / BytesPerMegabyte;
        Memory["GpuAllocations"] = Gpu.AllocationCount;
    }
    return Memory;
}

core::Json Runtime::Inspect() const {
    const auto* const ParticleState = Self->ActiveWorld.TryGetResource<particles::ParticleInstances>();
    const auto InspectOne = [this](std::string_view Name) {
        return InspectSubsystem(Name).value_or(core::Json());
    };
    core::Json Json = InspectOne("runtime");
    Json["HotReload"] = InspectOne("hot_reload");
    Json["JobPool"] = InspectOne("jobs");
    Json["Platform"] = Self->PlatformLayer.Inspect();
    Json["Vfs"] = Self->Vfs.Inspect();
    Json["FileWatcher"] = Self->Watcher.Inspect();
    Json["AssetManager"] = Self->Assets.Inspect();
    Json["Input"] = Self->InputActions[0].InspectLastResolved();
    Json["Physics"] = Self->Physics.Inspect(Self->ActiveWorld);
    Json["Animation"] = Self->Animation.Inspect(Self->ActiveWorld);
    Json["Audio"] = InspectOne("audio");
    Json["CameraRig"] = gameplay::InspectCameraRigs(Self->ActiveWorld);
    Json["Particles"] =
        Self->Particles.Inspect(ParticleState != nullptr ? *ParticleState : particles::ParticleInstances{});
    Json["ColorLut"] = Self->Extractor.LookLutCache.Inspect();
    Json["World"] = Self->ActiveWorld.Inspect();
    Json["Systems"] = Self->Systems.Inspect();
    Json["GameModule"] = InspectOne("game");
    Json["Multiplayer"] = InspectOne("multiplayer");

    if (Self->RendererLayer != nullptr) {
        Json["Renderer"] = Self->RendererLayer->Inspect();
    }
    if (Self->Ui != nullptr) {
        Json["Ui"] = Self->Ui->Inspect();
    }
    return Json;
}

}  // namespace plana::runtime
