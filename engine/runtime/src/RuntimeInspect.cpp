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

std::span<const std::string_view> Runtime::GetEngineStateNames() noexcept {
    return EngineStateNames;
}

core::Json Runtime::Impl::InspectSelf() const {
    return core::Json{
        {"subsystem", "plana::runtime::Runtime"},
        {"instance_name", Config.InstanceName},
        {"initialized", Initialized},
        {"mode", Config.Mode == RuntimeMode::Headless ? "Headless" : "Window"},
        {"graphics_active", Owner.IsGraphicsActive()},
        {"fixed_tick_hz", Config.Project.FixedTickHz},
        {"fixed_timestep_sec", Config.GetFixedTimestepSec()},
        {"simulation_paused", SimulationPaused},
        {"play_started", PlayStart.Started},
        {"game_paused", Owner.IsGamePaused()},
        {"play_speed", PlaySpeed},
        {"scene_loading",
         {
             {"stage", core::EnumName(SceneLoading.Stage)},
             {"assets", SceneLoading.Assets.GetCount()},
             {"loaded_assets", SceneLoading.Assets.GetLoadedCount()},
         }},
        {"rewind",
         {
             {"length_sec", Owner.GetRewindTimeline().LengthSec},
             {"time_sec", Owner.GetRewindTimeline().CurrentSec},
             {"seeking", Owner.GetRewindTimeline().Seeking},
         }},
        {"viewer_camera",
         {
             {"enabled", ViewerCamera.Enabled},
             {"placed", ViewerCamera.Placed},
             {"position",
              core::Json::MakeArray(
                  {ViewerCamera.Pose.Position.X, ViewerCamera.Pose.Position.Y, ViewerCamera.Pose.Position.Z}
              )},
         }},
        {"random_seed", ActiveWorld.GetDeterministicSeed()},
        {"agent_ipc_port_configured", Config.AgentIpcPort},
        {"stats",
         {
             {"frames_executed", Stats.FramesExecuted},
             {"timing_warmup_frames", Config.TimingWarmupFrames},
             {"sim_ticks_executed", Stats.SimTicksExecuted},
             {"hot_reload_events_applied", Stats.HotReloadEventsApplied},
             {"shader_hot_reloads_applied", Stats.ShaderHotReloadsApplied},
             {"shader_files_watched", ShaderWatcher.GetWatchedCount()},
         }},
    };
}

core::Json Runtime::Impl::InspectHotReload() const {
    core::Json Failed = core::Json::MakeArray();
    for (const auto& [Path, Message] : FileProblems) {
        Failed.PushBack({{"path", Path}, {"error", Message}});
    }
    return core::Json{
        {"failed", std::move(Failed)},
        {"asset_cooking", GameRecooker != nullptr ? GameRecooker->Inspect() : core::Json()},
        {"engine_asset_cooking", EngineRecooker != nullptr ? EngineRecooker->Inspect() : core::Json()},
    };
}

core::Json Runtime::Impl::InspectGame() const {
    const gameplay::IGameModule* const Module = GameModule;
    core::Json Game{
        {"active", Module != nullptr ? std::string(Module->GetName()) : std::string{}},
        {"scene_required", ActiveWorld.GetRequiredGameModule()},
        {"scene_mismatch", SceneGameModuleMismatch},
        {"game_state", core::Json{}},
    };
    if (const auto* States = ActiveWorld.TryGetResource<gameplay::GameStateResource>()) {
        Game["game_state"] = std::string(States->Current.GetText());
        Game["game_pause"] = std::string(States->Pause.GetText());
        Game["initial_game_state"] = std::string(States->Initial.GetText());
    }
    return Game;
}

core::Json Runtime::Impl::InspectAudio() const {
    core::Json State = Audio.Inspect();
    State["sound_voices"] = Sounds.Inspect();
    State["weather"] = WeatherPlayer.Inspect();
    if (const auto* Clock = ActiveWorld.TryGetResource<world::AudioClock>()) {
        State["clock"] = {
            {"frames", Clock->Frames},
            {"sample_rate", Clock->SampleRate},
            {"seconds", Clock->GetSec()},
        };
    }
    return State;
}

std::optional<core::Json> Runtime::InspectEngineState(std::string_view Name) const {
    if (Name == "runtime") {
        return Self->InspectSelf();
    }
    if (Name == "world") {
        return Self->ActiveWorld.Inspect();
    }
    if (Name == "render") {
        return Self->RendererLayer != nullptr
            ? Self->RendererLayer->Inspect()
            : core::Json{{"subsystem", "plana::render::Renderer"}, {"initialized", false}};
    }
    if (Name == "rhi") {
        return Self->RendererLayer != nullptr ? Self->RendererLayer->GetDevice().Inspect()
                                              : core::Json{{"subsystem", "plana::rhi::Device"}, {"initialized", false}};
    }
    if (Name == "platform") {
        return Self->PlatformLayer.Inspect();
    }
    if (Name == "jobs") {
        return core::Json{{"frame", Self->Jobs.Inspect()}, {"background", Self->BackgroundJobs.Inspect()}};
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
                                   : core::Json{{"subsystem", "plana::ui::UiWorld"}, {"initialized", false}};
    }
    if (Name == "audio") {
        return Self->InspectAudio();
    }
    return std::nullopt;
}

core::Json Runtime::InspectEntityEngineState(world::EntityId Entity) const {
    return core::Json{
        {"physics", Self->Physics.InspectEntity(Self->ActiveWorld, Entity)},
        {"anim", Self->Animation.InspectEntity(Self->ActiveWorld, Entity)},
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

core::Json Runtime::Impl::BuildTickStatsJson() const {
    return core::Json{
        {"last_frame_ticks", Stats.LastFrameTicks},
        {"max_frame_ticks", Stats.MaxFrameTicks},
        {"max_ticks_per_frame", Config.MaxTicksPerFrame},
        {"last_tick_ms", Stats.LastTickTimeMs},
        {"avg_tick_ms", Stats.AverageTickTimeMs},
        {"max_tick_ms", Stats.MaxTickTimeMs},
        {"timed_ticks", Stats.TimedTicks},
        {"tick_budget_ms", Config.GetFixedTimestepSec() * 1000.0},
        {"dropped_sim_time_sec", Stats.DroppedSimTimeSec},
        {"frames_with_dropped_sim_time", Stats.FramesWithDroppedSimTime},
    };
}

core::Json Runtime::Impl::BuildCpuStageTimingsJson() const {
    core::Json CpuStagesJson = core::Json::MakeObject();
    for (usize Index = 0; Index < Stats.StageTimings.size(); ++Index) {
        const auto Stage = static_cast<world::SystemStage>(Index);
        const StageTimingStats& Timing = Stats.StageTimings[Index];
        CpuStagesJson[std::string(core::EnumName(Stage))] = {
            {"last_ms", Timing.LastMs},
            {"avg_ms", Timing.AverageMs},
            {"max_ms", Timing.MaxMs},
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

core::Json Runtime::Impl::BuildGpuTimingsJson() const {
    if (!Owner.IsGraphicsActive()) {
        return core::Json{{"graphics_active", false}};
    }
    const rhi::Device& Device = RendererLayer->GetDevice();
    const render::RenderFrameStats& RStats = RendererLayer->GetLastFrameStats();
    core::Json PassesArray = core::Json::MakeArray();
    for (const rhi::GpuPassTiming& Pass : Device.GetLastGpuPassTimings()) {
        PassesArray.PushBack({
            {"name", Pass.Name},
            {"duration_ms", Pass.DurationMs},
        });
    }
    return core::Json{
        {"graphics_active", true},
        {"timestamps_supported", Device.GetProperties().SupportsTimestampQueries},
        {"frame_time_ms", Device.GetLastGpuFrameTimeMs()},
        {"draw_calls", RStats.DrawCalls},
        {"instances_submitted", RStats.InstancesSubmitted},
        {"shadow_cascades_rendered", RStats.ShadowCascadesRendered},
        {"triangles_submitted", RStats.TrianglesSubmitted},
        {"debug_lines_submitted", RStats.DebugLinesSubmitted},
        {"overlay_draw_calls", RStats.OverlayDrawCalls},
        {"uploaded_asset_bytes", RStats.UploadedAssetBytes},
        {"passes", std::move(PassesArray)},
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

core::Json Runtime::Impl::BuildSystemTimingsJson(u32 TopSystems) const {
    core::Json Timings = core::Json::MakeArray();
    for (const SystemTimingInfo& System : Owner.GetSystemsByTotalTime(TopSystems)) {
        Timings.PushBack({
            {"name", System.Name},
            {"stage", std::string(core::EnumName(System.Stage))},
            {"runs", System.Timing.RunCount},
            {"total_ms", System.Timing.TotalMs},
            {"avg_ms", System.Timing.TotalMs / static_cast<f64>(System.Timing.RunCount)},
            {"max_ms", System.Timing.MaxMs},
        });
    }
    return Timings;
}

core::Json Runtime::Impl::BuildSlowestRecentFrameJson() const {
    const FrameSample* const Slowest = Frames.FindSlowest();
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
        SystemsJson.PushBack({{"name", std::string(System.System.GetText())}, {"ms", System.Ms}});
    }
    return core::Json{
        {"frame", Slowest->FrameIndex},
        {"wall_ms", Slowest->WallMs},
        {"ticks", Slowest->Ticks},
        {"stages_ms", std::move(StagesJson)},
        {"slowest_systems", std::move(SystemsJson)},
    };
}

core::Json Runtime::Impl::BuildMemoryJson() const {
    constexpr f64 BytesPerMegabyte = 1024.0 * 1024.0;
    core::Json Memory = core::Json::MakeObject();
    if (const std::optional<u64> Process = platform::GetProcessMemoryBytes(); Process.has_value()) {
        Memory["process_mb"] = static_cast<f64>(*Process) / BytesPerMegabyte;
    }
    if (Owner.IsGraphicsActive()) {
        const rhi::GpuMemoryStats Gpu = RendererLayer->GetDevice().GetMemoryStats();
        Memory["gpu_used_mb"] = static_cast<f64>(Gpu.UsedBytes) / BytesPerMegabyte;
        Memory["gpu_reserved_mb"] = static_cast<f64>(Gpu.ReservedBytes) / BytesPerMegabyte;
        Memory["video_memory_used_mb"] = static_cast<f64>(Gpu.VideoMemoryUsedBytes) / BytesPerMegabyte;
        Memory["gpu_allocations"] = Gpu.AllocationCount;
    }
    return Memory;
}

core::Json Runtime::CapturePerformanceSnapshot(const PerformanceSnapshotOptions& Options) {
    core::Json ValidationJson{
        {"enabled", false},
        {"error_count", 0u},
        {"warning_count", 0u},
    };
    if (IsGraphicsActive()) {
        const rhi::Device& Device = Self->RendererLayer->GetDevice();
        const rhi::ValidationStats Value = Device.GetValidationStats();
        ValidationJson = {
            {"enabled", Device.IsValidationEnabled()},
            {"error_count", Value.ErrorCount},
            {"warning_count", Value.WarningCount},
        };
    }

    const FrameHistory& Frames = Self->Frames;
    core::Json Snapshot{
        {"instance_name", Self->Config.InstanceName},
        {"frames_executed", Self->Stats.FramesExecuted},
        {"sim_ticks_executed", Self->Stats.SimTicksExecuted},
        {"frame_wall_time_ms",
         {
             {"last_ms", Self->Stats.LastFrameTimeMs},
             {"avg_ms", Self->Stats.AverageFrameTimeMs},
             {"max_ms", Self->Stats.MaxFrameTimeMs},
             {"total_ms", Self->Stats.TotalWallTimeMs},
             {"timed_frames", Self->Stats.TimedFrames},
             {"long_frames", Self->Stats.LongFrames},
             {"long_frame_threshold_ms", GetLongFrameThresholdMs()},
             {"warmup_frames", Self->Config.TimingWarmupFrames},
             {"recent_frames", Frames.GetCount()},
             {"recent_p50_ms", Frames.GetWallMsPercentile(0.50)},
             {"recent_p95_ms", Frames.GetWallMsPercentile(0.95)},
             {"recent_p99_ms", Frames.GetWallMsPercentile(0.99)},
         }},
        {"slowest_recent_frame", Self->BuildSlowestRecentFrameJson()},
        {"ticks", Self->BuildTickStatsJson()},
        {"cpu_stages_ms", Self->BuildCpuStageTimingsJson()},
        {"systems_ms", Self->BuildSystemTimingsJson(Options.TopSystems)},
        {"gpu", Self->BuildGpuTimingsJson()},
        {"assets",
         {
             {"pending_async_jobs", Self->Assets.GetPendingAsyncCount()},
         }},
        {"audio_output",
         {
             {"device_open", Self->Audio.IsDeviceRunning()},
             {"played_frames", Self->Audio.GetOutputPlayedFrames()},
             {"underrun_frames", Self->Audio.GetOutputUnderrunFrames()},
             {"overflow_frames", Self->Audio.GetOutputOverflowFrames()},
         }},
        {"world",
         {
             {"alive_entities", Self->ActiveWorld.GetAliveEntityCount()},
             {"debug_lines", Self->ActiveWorld.GetDebugDraw().GetLineCount()},
             {"hot_reload_events", Self->Stats.HotReloadEventsApplied},
         }},
        {"memory", Self->BuildMemoryJson()},
        {"validation", std::move(ValidationJson)},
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
    Json["hot_reload"] = InspectOne("hot_reload");
    Json["job_system"] = InspectOne("jobs");
    Json["platform"] = Self->PlatformLayer.Inspect();
    Json["vfs"] = Self->Vfs.Inspect();
    Json["file_watcher"] = Self->Watcher.Inspect();
    Json["asset_manager"] = Self->Assets.Inspect();
    Json["input"] = Self->InputActions[0].InspectLastResolved();
    Json["physics"] = Self->Physics.Inspect(Self->ActiveWorld);
    Json["animation"] = Self->Animation.Inspect(Self->ActiveWorld);
    Json["audio"] = InspectOne("audio");
    Json["camera_rig"] = gameplay::InspectCameraRigs(Self->ActiveWorld);
    Json["particles"] =
        Self->Particles.Inspect(ParticleState != nullptr ? *ParticleState : particles::ParticleInstances{});
    Json["color_lut"] = Self->Extractor.LookLutCache.Inspect();
    Json["world"] = Self->ActiveWorld.Inspect();
    Json["systems"] = Self->Systems.Inspect();
    Json["game_module"] = InspectOne("game");
    Json["multiplayer"] = InspectOne("multiplayer");

    if (Self->RendererLayer != nullptr) {
        Json["renderer"] = Self->RendererLayer->Inspect();
    }
    if (Self->Ui != nullptr) {
        Json["ui"] = Self->Ui->Inspect();
    }
    return Json;
}

}  // namespace plana::runtime
