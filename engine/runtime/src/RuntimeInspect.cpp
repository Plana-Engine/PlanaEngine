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

constexpr std::array<std::string_view, 18> EngineStateNames = {
    "runtime",
    "world",
    "render",
    "rhi",
    "platform",
    "jobs",
    "vfs",
    "watcher",
    "asset",
    "hot_reload",
    "physics",
    "anim",
    "input",
    "camera_rig",
    "game",
    "audio",
    "systems",
    "ui",
};

}  // namespace

std::span<const std::string_view> Runtime::GetEngineStateNames() noexcept {
    return EngineStateNames;
}

core::Json Runtime::InspectSelf() const {
    return core::Json{
        {"Subsystem", "plana::runtime::Runtime"},
        {"InstanceName", Self->Config.InstanceName},
        {"Initialized", Self->Initialized},
        {"Mode", Self->Config.Mode == RuntimeMode::Headless ? "Headless" : "Window"},
        {"GraphicsActive", IsGraphicsActive()},
        {"FixedTickHz", Self->Config.Project.FixedTickHz},
        {"FixedTimestepSec", Self->Config.GetFixedTimestepSec()},
        {"SimulationPaused", Self->SimulationPaused},
        {"PlayStarted", Self->PlayStart.Started},
        {"GamePaused", IsGamePaused()},
        {"PlaySpeed", Self->PlaySpeed},
        {"Rewind",
         {
             {"LengthSec", GetRewindTimeline().LengthSec},
             {"TimeSec", GetRewindTimeline().CurrentSec},
             {"Seeking", GetRewindTimeline().Seeking},
         }},
        {"ViewerCamera",
         {
             {"Enabled", Self->ViewerCamera.Enabled},
             {"Placed", Self->ViewerCamera.Placed},
             {"Position",
              core::Json::MakeArray(
                  {Self->ViewerCamera.Pose.Position.X,
                   Self->ViewerCamera.Pose.Position.Y,
                   Self->ViewerCamera.Pose.Position.Z}
              )},
         }},
        {"RandomSeed", Self->ActiveWorld.GetDeterministicSeed()},
        {"AgentIpcPortConfigured", Self->Config.AgentIpcPort},
        {"Stats",
         {
             {"FramesExecuted", Self->Stats.FramesExecuted},
             {"TimingWarmupFrames", Self->Config.TimingWarmupFrames},
             {"SimTicksExecuted", Self->Stats.SimTicksExecuted},
             {"HotReloadEventsApplied", Self->Stats.HotReloadEventsApplied},
             {"ShaderHotReloadsApplied", Self->Stats.ShaderHotReloadsApplied},
             {"ShaderFilesWatched", Self->ShaderWatcher.GetWatchedCount()},
         }},
    };
}

core::Json Runtime::Impl::InspectHotReload() const {
    core::Json Failed = core::Json::MakeArray();
    for (const auto& [Path, Message] : ReloadFailures) {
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
    if (const auto* Clock = ActiveWorld.TryGetResource<world::AudioClock>()) {
        State["Clock"] = {
            {"Frames", Clock->Frames},
            {"SampleRate", Clock->SampleRate},
            {"Seconds", Clock->GetSec()},
        };
    }
    return State;
}

std::optional<core::Json> Runtime::InspectEngineState(std::string_view Name) const {
    if (Name == "runtime") {
        return InspectSelf();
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
        physics::FollowEditedTransform(Self->ActiveWorld, Entity);
    }
    Self->ActiveWorld.SyncTransforms();
    return {};
}

core::Json Runtime::BuildTickStatsJson() const {
    return core::Json{
        {"LastFrameTicks", Self->Stats.LastFrameTicks},
        {"MaxFrameTicks", Self->Stats.MaxFrameTicks},
        {"MaxTicksPerFrame", Self->Config.MaxTicksPerFrame},
        {"LastTickMs", Self->Stats.LastTickTimeMs},
        {"AvgTickMs", Self->Stats.AverageTickTimeMs},
        {"MaxTickMs", Self->Stats.MaxTickTimeMs},
        {"TimedTicks", Self->Stats.TimedTicks},
        {"TickBudgetMs", Self->Config.GetFixedTimestepSec() * 1000.0},
        {"DroppedSimTimeSec", Self->Stats.DroppedSimTimeSec},
        {"FramesWithDroppedSimTime", Self->Stats.FramesWithDroppedSimTime},
    };
}

core::Json Runtime::BuildCpuStageTimingsJson() const {
    core::Json CpuStagesJson = core::Json::MakeObject();
    for (usize Index = 0; Index < Self->Stats.StageTimings.size(); ++Index) {
        const auto Stage = static_cast<world::SystemStage>(Index);
        const StageTimingStats& Timing = Self->Stats.StageTimings[Index];
        CpuStagesJson[std::string(core::EnumName(Stage))] = {
            {"LastMs", Timing.LastMs},
            {"AvgMs", Timing.AverageMs},
            {"MaxMs", Timing.MaxMs},
        };
    }
    return CpuStagesJson;
}

f64 Runtime::GetLongFrameThresholdMs() const noexcept {
    return Self->Config.GetFixedTimestepSec() * 1500.0;
}

const FrameHistory& Runtime::GetFrameHistory() const noexcept {
    return Self->Frames;
}

core::Json Runtime::BuildGpuTimingsJson() const {
    if (!IsGraphicsActive()) {
        return core::Json{{"GraphicsActive", false}};
    }
    const rhi::Device& Device = Self->RendererLayer->GetDevice();
    const render::RenderFrameStats& RStats = Self->RendererLayer->GetLastFrameStats();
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

std::vector<SystemTimingInfo> Runtime::GetSystemsByTotalTime(u32 Count) const {
    std::vector<SystemTimingInfo> Systems;
    Self->Systems.ForEachSystemTiming(
        [&Systems](const world::SystemDescription& System, const world::SystemTiming& Timing) {
            if (Timing.RunCount > 0) {
                Systems.push_back(SystemTimingInfo{.Name = System.Name, .Stage = System.Stage, .Timing = Timing});
            }
        }
    );
    std::ranges::sort(Systems, [](const SystemTimingInfo& Left, const SystemTimingInfo& Right) {
        return Left.Timing.TotalMs > Right.Timing.TotalMs;
    });
    if (Count > 0 && Systems.size() > Count) {
        Systems.resize(Count);
    }
    return Systems;
}

core::Json Runtime::BuildSystemTimingsJson(u32 TopSystems) const {
    core::Json Systems = core::Json::MakeArray();
    for (const SystemTimingInfo& System : GetSystemsByTotalTime(TopSystems)) {
        Systems.PushBack({
            {"Name", System.Name},
            {"Stage", std::string(core::EnumName(System.Stage))},
            {"Runs", System.Timing.RunCount},
            {"TotalMs", System.Timing.TotalMs},
            {"AvgMs", System.Timing.TotalMs / static_cast<f64>(System.Timing.RunCount)},
            {"MaxMs", System.Timing.MaxMs},
        });
    }
    return Systems;
}

core::Json Runtime::BuildSlowestRecentFrameJson() const {
    const FrameSample* const Slowest = Self->Frames.FindSlowest();
    if (Slowest == nullptr) {
        return core::Json{};
    }
    core::Json StagesJson = core::Json::MakeObject();
    for (const world::SystemStage Stage : world::StagesOf<world::SystemStage>) {
        StagesJson[std::string(core::EnumName(Stage))] = Slowest->StageMs[static_cast<usize>(Stage)];
    }
    core::Json SystemsJson = core::Json::MakeArray();
    for (const FrameSystemTime& System : Slowest->SlowestSystems) {
        if (System.System.IsEmpty()) {
            break;
        }
        SystemsJson.PushBack({{"Name", std::string(System.System.GetText())}, {"Ms", System.Ms}});
    }
    return core::Json{
        {"Frame", Slowest->FrameIndex},
        {"WallMs", Slowest->WallMs},
        {"Ticks", Slowest->Ticks},
        {"StagesMs", std::move(StagesJson)},
        {"SlowestSystems", std::move(SystemsJson)},
    };
}

core::Json Runtime::BuildMemoryJson() const {
    constexpr f64 BytesPerMegabyte = 1024.0 * 1024.0;
    core::Json Memory = core::Json::MakeObject();
    if (const std::optional<u64> Process = platform::GetProcessMemoryBytes(); Process.has_value()) {
        Memory["ProcessMb"] = static_cast<f64>(*Process) / BytesPerMegabyte;
    }
    if (IsGraphicsActive()) {
        const rhi::GpuMemoryStats Gpu = Self->RendererLayer->GetDevice().GetMemoryStats();
        Memory["GpuUsedMb"] = static_cast<f64>(Gpu.UsedBytes) / BytesPerMegabyte;
        Memory["GpuReservedMb"] = static_cast<f64>(Gpu.ReservedBytes) / BytesPerMegabyte;
        Memory["VideoMemoryUsedMb"] = static_cast<f64>(Gpu.VideoMemoryUsedBytes) / BytesPerMegabyte;
        Memory["GpuAllocations"] = Gpu.AllocationCount;
    }
    return Memory;
}

core::Json Runtime::CapturePerformanceSnapshot(const PerformanceSnapshotOptions& Options) {
    core::Json ValidationJson{
        {"Enabled", false},
        {"ErrorCount", 0u},
        {"WarningCount", 0u},
    };
    if (IsGraphicsActive()) {
        const rhi::Device& Device = Self->RendererLayer->GetDevice();
        const rhi::ValidationStats Value = Device.GetValidationStats();
        ValidationJson = {
            {"Enabled", Device.IsValidationEnabled()},
            {"ErrorCount", Value.ErrorCount},
            {"WarningCount", Value.WarningCount},
        };
    }

    const FrameHistory& Frames = Self->Frames;
    core::Json Snapshot{
        {"InstanceName", Self->Config.InstanceName},
        {"FramesExecuted", Self->Stats.FramesExecuted},
        {"SimTicksExecuted", Self->Stats.SimTicksExecuted},
        {"FrameWallTimeMs",
         {
             {"LastMs", Self->Stats.LastFrameTimeMs},
             {"AvgMs", Self->Stats.AverageFrameTimeMs},
             {"MaxMs", Self->Stats.MaxFrameTimeMs},
             {"TotalMs", Self->Stats.TotalWallTimeMs},
             {"TimedFrames", Self->Stats.TimedFrames},
             {"LongFrames", Self->Stats.LongFrames},
             {"LongFrameThresholdMs", GetLongFrameThresholdMs()},
             {"WarmupFrames", Self->Config.TimingWarmupFrames},
             {"RecentFrames", Frames.GetCount()},
             {"RecentP50Ms", Frames.GetWallMsPercentile(0.50)},
             {"RecentP95Ms", Frames.GetWallMsPercentile(0.95)},
             {"RecentP99Ms", Frames.GetWallMsPercentile(0.99)},
         }},
        {"SlowestRecentFrame", BuildSlowestRecentFrameJson()},
        {"Ticks", BuildTickStatsJson()},
        {"CpuStagesMs", BuildCpuStageTimingsJson()},
        {"SystemsMs", BuildSystemTimingsJson(Options.TopSystems)},
        {"Gpu", BuildGpuTimingsJson()},
        {"Assets",
         {
             {"PendingAsyncJobs", Self->Assets.GetPendingAsyncCount()},
         }},
        {"AudioOutput",
         {
             {"DeviceOpen", Self->Audio.IsDeviceRunning()},
             {"PlayedFrames", Self->Audio.GetOutputPlayedFrames()},
             {"UnderrunFrames", Self->Audio.GetOutputUnderrunFrames()},
             {"OverflowFrames", Self->Audio.GetOutputOverflowFrames()},
         }},
        {"World",
         {
             {"AliveEntities", Self->ActiveWorld.GetAliveEntityCount()},
             {"DebugLines", Self->ActiveWorld.GetDebugDraw().GetLineCount()},
             {"HotReloadEvents", Self->Stats.HotReloadEventsApplied},
         }},
        {"Memory", BuildMemoryJson()},
        {"Validation", std::move(ValidationJson)},
    };

    if (Options.ResetPeaks) {
        Self->Stats.MaxFrameTimeMs = Self->Stats.LastFrameTimeMs;
        Self->Stats.MaxTickTimeMs = Self->Stats.LastTickTimeMs;
        Self->Stats.MaxFrameTicks = Self->Stats.LastFrameTicks;
        for (StageTimingStats& Timing : Self->Stats.StageTimings) {
            Timing.MaxMs = Timing.LastMs;
        }
        Self->Systems.ResetTimingPeaks();
        Self->Frames.Clear();
    }

    return Snapshot;
}

core::Json Runtime::Inspect() const {
    const auto* const ParticleState = Self->ActiveWorld.TryGetResource<particles::ParticleInstances>();
    const auto InspectOne = [this](std::string_view Name) {
        return InspectEngineState(Name).value_or(core::Json());
    };
    core::Json Json = InspectOne("runtime");
    Json["HotReload"] = InspectOne("hot_reload");
    Json["JobSystem"] = InspectOne("jobs");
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

    if (Self->RendererLayer != nullptr) {
        Json["Renderer"] = Self->RendererLayer->Inspect();
    }
    if (Self->Ui != nullptr) {
        Json["Ui"] = Self->Ui->Inspect();
    }
    return Json;
}

}  // namespace plana::runtime
