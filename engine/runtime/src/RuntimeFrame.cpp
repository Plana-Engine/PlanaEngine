// One rendered frame (Runtime::StepFrame) in its parts: frame clock, input, the fixed ticks, render interpolation,
// render, frame stats.
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <limits>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "RuntimeImpl.h"
#include "RuntimeWriteKey.h"
#include "plana/anim/SkinnedMeshRuntimeComponent.h"
#include "plana/audio/AudioPacer.h"
#include "plana/core/Assert.h"
#include "plana/core/EngineRates.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/core/ScopeExit.h"
#include "plana/gameplay/Player.h"
#include "plana/render/GpuAssetCache.h"
#include "plana/runtime/InputTickLog.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace plana::runtime {

namespace {

void CollectAssetPaths(const core::Json& Value, std::vector<std::string>& OutPaths) {
    if (const std::string* Text = Value.AsString()) {
        if (Text->starts_with("engine://") || Text->starts_with("game://")) {
            OutPaths.push_back(*Text);
        }
    }
    for (const core::Json& Element : Value.Elements()) {
        CollectAssetPaths(Element, OutPaths);
    }
    for (const auto& [Key, Member] : Value.Members()) {
        CollectAssetPaths(Member, OutPaths);
    }
}

// Every content path a component of a live entity names (a hidden mesh, an emitter's texture), so a scene load keeps
// what the scene holds even when its first frame does not draw it.
std::vector<std::string> CollectWorldAssetPaths(const world::World& SourceWorld) {
    std::vector<std::string> Paths;
    for (const world::EntityId Entity : SourceWorld.GetAliveEntitiesSorted()) {
        CollectAssetPaths(SourceWorld.SerializeEntity(Entity), Paths);
    }
    std::ranges::sort(Paths);
    const auto [First, Last] = std::ranges::unique(Paths);
    Paths.erase(First, Last);
    return Paths;
}

}  // namespace

// How far this frame moves the clock.
struct Runtime::FrameClock {
    f64 FrameDeltaSec = 0.0;
    // RuntimeConfig::DeterministicClock in Headless mode: every frame advances by the configured frame time.
    bool Deterministic = false;
    // Past RuntimeConfig::TimingWarmupFrames: the frame counts in the timing aggregates.
    bool Timed = false;
};

// CPU time per stage this frame (RuntimeStats::StageTimings).
struct Runtime::StageTimes {
    std::array<f64, world::StageCount<world::SystemStage>> Ms{};
    core::Timer Timer;

    void Restart() noexcept {
        Timer.Reset();
    }
    // Adds the time since the last Restart or Lap to Stage.
    void Lap(world::SystemStage Stage) noexcept {
        Ms[static_cast<usize>(Stage)] += Timer.LapSec() * 1000.0;
    }
};

// How this frame's ticks relate to wall time. Fast forward feeds the stepper more time (more ticks at the normal step;
// not on the deterministic clock, which keeps one tick per frame); slow motion shortens each tick's dt. A replay plays
// its recorded tick times, so its slow motion runs fewer ticks per frame instead of shorter ones.
struct Runtime::TickPace {
    f64 FastForward = 1.0;
    f64 SlowMotion = 1.0;
    bool Replaying = false;
};

// One tick's game time (world::FixedTime): a paused tick has zero dt, a replayed tick its recorded dt.
struct Runtime::TickTime {
    f64 DeltaSec = 0.0;
    f64 Speed = 1.0;
    bool ReplayCatchingUp = false;
};

struct Runtime::FixedTicksResult {
    f64 InterpolationAlpha = 1.0;
    // world::FrameTime::GameDeltaSec.
    f64 GameDeltaSec = 0.0;
};

bool Runtime::StepFrame() {
    PLANA_PROFILE_SCOPE("Runtime::StepFrame");
    if (!Self->Initialized || Self->PlatformLayer.ShouldQuit() || !RunBoundaryHooks()) {
        return false;
    }
    const core::Timer StepWallTimer;
    const FrameClock Clock = AdvanceFrameClock();
    StageTimes Stages;
    std::optional<FrameContext> Context = BeginFrame(Clock, Stages);
    if (!Context.has_value()) {
        return false;
    }
    const std::optional<FixedTicksResult> Ticks = RunFixedTicks(*Context, Clock, Stages);
    if (!Ticks.has_value()) {
        return false;
    }
    SetRenderInterpolation(*Context, Clock, *Ticks);
    if (!RunFrameStages(*Context, Stages)) {
        return false;
    }
    RecordFrameStats(StepWallTimer.ElapsedMs(), Clock, Stages);
    PLANA_PROFILE_FRAME();
    return !Self->PlatformLayer.ShouldQuit();
}

bool Runtime::RunBoundaryHooks() {
    if (Self->InBoundaryHook || Self->BoundaryHooks.empty()) {
        return true;
    }
    const core::ScopeExit ClearBoundaryFlag([this] {
        Self->InBoundaryHook = false;
    });
    Self->InBoundaryHook = true;
    const std::vector<Impl::BoundaryHookEntry> HooksCopy = Self->BoundaryHooks;
    for (const Impl::BoundaryHookEntry& Entry : HooksCopy) {
        if (Entry.Hook) {
            Entry.Hook();
        }
    }
    return !Self->PlatformLayer.ShouldQuit();
}

Runtime::FrameClock Runtime::AdvanceFrameClock() {
    const f64 MeasuredDeltaSec = Self->FrameTimer.LapSec();
    const bool Deterministic = Self->Config.DeterministicClock && (Self->Config.Mode == RuntimeMode::Headless);
    const bool UsePacer = !Deterministic && Self->Config.Mode == RuntimeMode::Window && Self->Config.EnableVSync;
    // With a sound card, its ring level nudges how much wall time the fixed stepper sees, so ticks (which mix the
    // audio) run at the device's rate instead of drifting against it.
    f64 FrameDeltaSec = MeasuredDeltaSec;
    if (Self->Audio.IsDeviceRunning() && !Self->Audio.IsOutputSuspended()) {
        const f64 TickFrames = Self->Config.GetFixedTimestepSec() * static_cast<f64>(core::AudioSampleRateHz);
        const audio::AudioPacerConfig PacerConfig{
            .TargetBufferedFrames = audio::ComputeTargetBufferedFrames(Self->Config.GetFixedTimestepSec()),
            .DeadZoneFrames = UsePacer ? static_cast<u32>(TickFrames) : 0u,
        };
        FrameDeltaSec *= audio::ComputeAudioPaceScale(Self->Audio.GetOutputBufferedFrames(), PacerConfig);
    }
    if (Deterministic) {
        FrameDeltaSec = Self->Config.GetDeterministicFrameSec();
    } else if (UsePacer) {
        // Vsync blocks the loop in bursts while the display shows every frame for one refresh.
        FrameDeltaSec = Self->Pacer.Advance(FrameDeltaSec);
    }
    return FrameClock{
        .FrameDeltaSec = FrameDeltaSec,
        .Deterministic = Deterministic,
        .Timed = Self->Stats.FramesExecuted + 1u > Self->Config.TimingWarmupFrames,
    };
}

std::optional<FrameContext> Runtime::BeginFrame(const FrameClock& Clock, StageTimes& Stages) {
    Stages.Restart();
    PollHotReloadIfDue();
    const platform::InputFrame Input =
        Self->PlatformLayer.PollEvents(Self->Stats.SimTicksExecuted, static_cast<f32>(Clock.FrameDeltaSec));
    if (Input.QuitRequested) {
        return std::nullopt;
    }

    // Throttle CPU spin when SDL window is minimized (0x0 pixel extent).
    if (Self->Config.Mode == RuntimeMode::Window &&
        (Self->PlatformLayer.GetWindowWidth() == 0 || Self->PlatformLayer.GetWindowHeight() == 0)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(8));
    }

    FrameContext Context{
        .FrameIndex = Self->Stats.FramesExecuted,
        .SimTick = Self->Stats.SimTicksExecuted,
        .FixedDeltaSec = Self->Config.GetFixedTimestepSec(),
        .FrameDeltaSec = Clock.FrameDeltaSec,
        .InterpolationAlpha = 0.0,
        .RandomSeed = Self->Config.RandomSeed,
        .Input = Input,
    };
    RunFrameHooks(FrameHookPoint::BeforeTicks, Context);
    // What the frame's hooks (tools, tests) queued is in before the ticks.
    Self->Systems.RunFrameStartSyncPoint(Self->ActiveWorld);
    LatchFrameInput(Context.Input, Clock);
    Stages.Lap(world::SystemStage::Input);
    return Context;
}

void Runtime::PollHotReloadIfDue() {
    PLANA_PROFILE_SCOPE("Stage::Input");
    // Default: poll every frame in Headless, every 100 ms in Window.
    const u32 PollIntervalMs =
        Self->Config.HotReloadPollIntervalMs.value_or((Self->Config.Mode == RuntimeMode::Headless) ? 0u : 100u);
    if (!Self->FullReloadRequested && PollIntervalMs != 0u &&
        Self->HotReloadPollTimer.ElapsedMs() < static_cast<f64>(PollIntervalMs)) {
        return;
    }
    Self->HotReloadPollTimer.Reset();
    const u32 Reloaded = PollHotReload() + PollShaderHotReload();
    if (!Self->FullReloadRequested) {
        return;
    }
    Self->FullReloadRequested = false;
    bool ManifestReloaded = false;
    if (!Self->WatchedManifestLogicalPath.empty()) {
        const core::Result<void> Manifest = Self->Assets.ReloadManifest(Self->WatchedManifestLogicalPath);
        ManifestReloaded = Manifest.has_value();
        if (!Manifest) {
            PLANA_LOG_WARN(Runtime, "Reload all kept the old asset manifest: {}", Manifest.error().Message);
        }
    }
    PLANA_LOG_INFO(
        Runtime,
        "Reload all: {} changed file(s) reloaded, asset manifest {}",
        Reloaded,
        ManifestReloaded ? "reloaded" : "unchanged or absent"
    );
}

void Runtime::LatchViewerFrameInput(platform::InputFrame& Input, const FrameClock& Clock) {
    // The person's keys and mouse fly the viewer camera and never reach the game; injected input (AI agent, tests)
    // flies it too and still reaches the game.
    UpdateMouseLock(Input);
    (void)UpdateActiveCamera();
    if (!Clock.Deterministic && Self->FreeCameraEnabled) {
        ApplyFreeCameraInput(Input, std::clamp(Clock.FrameDeltaSec, 0.0, 0.1));
    }
    Self->AccumulatedLookDelta = core::Vec2{0.0f, 0.0f};
    Self->RightMouseLooking = false;
    if (!Input.Injected) {
        Input.ClearControls();
        Self->Latch.Reset();
        return;
    }
    Self->Latch.Accumulate(Input, Self->FreeCameraEnabled && Self->Config.Mode == RuntimeMode::Headless);
}

void Runtime::LatchFrameInput(platform::InputFrame& Input, const FrameClock& Clock) {
    if (Self->ViewerCamera.Enabled) {
        LatchViewerFrameInput(Input, Clock);
        return;
    }
    // Injected input (AI agent, tests) is never suppressed: suppression only stops what the person types and clicks
    // from reaching the game while DevTools has the input.
    const bool InputSuppressed = Self->SimulationInputSuppressed && !Input.Injected;
    if (InputSuppressed) {
        Input.ClearControls();
        Self->Latch.Reset();
    }

    UpdateMouseLock(Input);
    const bool MouseLocked = Self->PlatformLayer.IsMouseLocked();
    const bool FreeCameraLooking = Self->FreeCameraEnabled &&
        platform::InputActionMap::IsContextActionDown(
                                       Self->ActiveWorld.GetTuning<platform::InputBindingsParams>(),
                                       platform::FreeCameraInputContext,
                                       "look"_id,
                                       Input
        );
    Self->Latch.Accumulate(
        Input,
        !InputSuppressed &&
            (MouseLocked ||
             (Self->FreeCameraEnabled && (Self->Config.Mode == RuntimeMode::Headless || FreeCameraLooking)))
    );

    if (FreeCameraLooking) {
        Self->AccumulatedLookDelta += Input.LookDelta;
        Self->RightMouseLooking = true;
    } else {
        Self->AccumulatedLookDelta = core::Vec2{0.0f, 0.0f};
        Self->RightMouseLooking = false;
    }

    (void)UpdateActiveCamera();
    if (!Clock.Deterministic && Self->FreeCameraEnabled && !InputSuppressed) {
        platform::InputFrame CameraInput = Input;
        if (!Self->RightMouseLooking) {
            CameraInput.LookDelta = core::Vec2{0.0f, 0.0f};
        }
        Self->AccumulatedLookDelta = core::Vec2{0.0f, 0.0f};
        ApplyFreeCameraInput(CameraInput, std::clamp(Clock.FrameDeltaSec, 0.0, 0.1));
    }
}

std::optional<Runtime::FixedTicksResult> Runtime::RunFixedTicks(
    FrameContext& Context,
    const FrameClock& Clock,
    StageTimes& Stages
) {
    const bool Replaying = Self->Replay.Active;
    const TickPace Pace{
        .FastForward = Clock.Deterministic ? 1.0
            : Replaying                    ? Self->PlaySpeed
                                           : std::max(1.0, Self->PlaySpeed),
        .SlowMotion = std::min(1.0, Self->PlaySpeed),
        .Replaying = Replaying,
    };
    const core::FixedStepResult StepResult = Self->Stepper.Advance(Clock.FrameDeltaSec * Pace.FastForward);
    const u32 TickCount = Replaying ? GetReplayTicksThisFrame(StepResult.Ticks) : StepResult.Ticks;
    RecordDroppedSimTime(StepResult.DroppedSec);
    u32 TicksRun = 0;
    f64 TickGameTimeSec = 0.0;
    for (u32 TickOffset = 0; TickOffset < TickCount; ++TickOffset) {
        PLANA_PROFILE_SCOPE("Runtime::FixedTick");
        const core::Timer TickTimer;
        // A paused replay runs no tick at all, only requested single steps: its ticks are the recorded ones.
        if (Replaying && Self->SimulationPaused && Self->PendingSimulationSteps == 0) {
            break;
        }
        const std::optional<f64> TickDeltaSec = RunFixedTick(Context, Clock, Pace, TickOffset, Stages);
        if (!TickDeltaSec.has_value()) {
            return std::nullopt;
        }
        TickGameTimeSec += *TickDeltaSec;
        ++TicksRun;
        RecordTickDuration(TickTimer.ElapsedMs(), Clock.Timed);
    }
    Self->Stats.LastFrameTicks = TicksRun;
    Self->Stats.MaxFrameTicks = std::max(Self->Stats.MaxFrameTicks, TicksRun);

    FinishReplayIfDone();

    if (TickCount == 0) {
        Self->Animation.Step(Self->ActiveWorld, Self->Assets, Self->Jobs, 0.0f, Clock.Deterministic);
    }
    // Visual-only motion between ticks (particles) follows the frame time at the play speed; while paused only
    // single-stepped ticks move it. Transforms and the camera are drawn between the last two ticks (render
    // interpolation); a replay shows its latest tick.
    return FixedTicksResult{
        .InterpolationAlpha = Replaying ? 1.0 : ComputeInterpolationAlpha(StepResult.Alpha, Clock.Deterministic),
        .GameDeltaSec =
            Self->SimulationPaused ? TickGameTimeSec : Clock.FrameDeltaSec * Pace.FastForward * Pace.SlowMotion,
    };
}

std::optional<f64> Runtime::RunFixedTick(
    FrameContext& Context,
    const FrameClock& Clock,
    const TickPace& Pace,
    u32 TickOffset,
    StageTimes& Stages
) {
    // A paused tick runs every system with zero dt; a requested single step runs at normal speed.
    const bool SteppingWhilePaused = Self->SimulationPaused && Self->PendingSimulationSteps > 0;
    if (SteppingWhilePaused) {
        --Self->PendingSimulationSteps;
    }
    const bool TickPaused = Self->SimulationPaused && !SteppingWhilePaused;
    const f64 Speed = TickPaused ? 0.0 : Pace.SlowMotion;
    TickTime Time{
        .DeltaSec = std::max(0.0, Self->Config.GetFixedTimestepSec() * Speed),
        .Speed = Speed,
    };
    Context.SimTick = Self->Stats.SimTicksExecuted;
    Context.Input.Tick = Context.SimTick;
    Context.Input.DeltaSec = static_cast<f32>(Self->Config.GetFixedTimestepSec());

    Stages.Restart();
    platform::ResolvedInputActions TickInput = ResolveTickInput(Context.Input, Clock, Pace, TickOffset, Time);

#if !defined(NDEBUG) || defined(PLANA_ENABLE_ASSERTS)
    // Every edit path refuses an entity without the components its components require or with two that conflict;
    // this catches the C++ code (tests, engine modules) that puts entities together directly.
    if (const std::string RuleErrors = Self->ActiveWorld.RecheckComponentRules(); !RuleErrors.empty()) {
        PLANA_ASSERT(false, "entities break component rules:\n{}", RuleErrors);
    }
#endif
    // Before anything of this tick moves: the pose frames drawn between this tick and the next blend from.
    RecordRenderInterpolation();
    PublishTickResources(Context.SimTick, Clock, Pace, Time, std::move(TickInput));
    if (!RunFixedTickStages(Stages)) {
        return std::nullopt;
    }
    DropUntakenRequests(Context.SimTick);
    ApplyPendingSceneLoad();

    Context.Input.ClearKeyTransitions();
    ++Self->Stats.SimTicksExecuted;
    return Time.DeltaSec;
}

platform::ResolvedInputActions Runtime::ResolveTickInput(
    platform::InputFrame& Input,
    const FrameClock& Clock,
    const TickPace& Pace,
    u32 TickOffset,
    TickTime& InOutTime
) {
    core::Vec2 TickRigLookDelta{0.0f, 0.0f};
    if (TickOffset == 0) {
        TickRigLookDelta = Self->Latch.ConsumeInto(Input);
    } else {
        Input.ClearKeyTransitions();
        Input.ScrollDelta = 0.0f;
    }

    (void)UpdateActiveCamera();
    if (Clock.Deterministic) {
        if (TickOffset == 0 && Self->RightMouseLooking) {
            Input.LookDelta = Self->AccumulatedLookDelta;
            Self->AccumulatedLookDelta = core::Vec2{0.0f, 0.0f};
        } else {
            Input.LookDelta = core::Vec2{0.0f, 0.0f};
        }
        if (Self->FreeCameraEnabled) {
            ApplyFreeCameraInput(Input, Self->Config.GetFixedTimestepSec());
        }
    } else {
        Input.LookDelta = core::Vec2{0.0f, 0.0f};
    }

    platform::InputFrame ActionInput = Input;
    ActionInput.LookDelta = TickRigLookDelta;
    platform::ResolvedInputActions TickInput = Self->InputActions.Evaluate(
        Self->ActiveWorld.GetTuning<platform::InputBindingsParams>(),
        Self->ActiveWorld.GetResourceRevision<platform::InputBindingsParams>(),
        ActionInput
    );
    InputTickLog::ClearNegativeZeros(TickInput);
    if (Pace.Replaying) {
        InOutTime.ReplayCatchingUp = IsReplayCatchingUp();
        ReadReplayTick(TickInput, InOutTime.DeltaSec);
        InOutTime.Speed = InOutTime.DeltaSec / Self->Config.GetFixedTimestepSec();
    }
    RecordTickInput(TickInput, InOutTime.DeltaSec);
    return TickInput;
}

void Runtime::PublishTickResources(
    u64 Tick,
    const FrameClock& Clock,
    const TickPace& Pace,
    const TickTime& Time,
    platform::ResolvedInputActions&& TickInput
) {
    // The previous tick's messages are gone; the tick's input and time reach every engine and game system as World
    // resources (plana/world/Time.h).
    Self->ActiveWorld.ClearMessages();
    // Slot 0 is this machine's input (the only slot replays record and read); the other slots take what
    // SubmitPlayerInput gave for this tick, then empty.
    gameplay::PlayerInputs TickPlayerInputs = std::exchange(Self->SubmittedPlayerInputs, gameplay::PlayerInputs{});
    TickPlayerInputs.Slots[0] = std::move(TickInput);
    Self->ActiveWorld.SetResource(std::move(TickPlayerInputs));
    Self->ActiveWorld.SetResource(
        world::FixedTime{
            .Tick = Tick,
            .StepSec = Self->Config.GetFixedTimestepSec(),
            .DeltaSec = Time.DeltaSec,
            .Speed = Time.Speed,
            .RealTime = std::abs(Time.Speed - 1.0) < 1.0e-6 && std::abs(Pace.FastForward - 1.0) < 1.0e-6 &&
                !Time.ReplayCatchingUp,
            .Deterministic = Clock.Deterministic,
        }
    );
}

bool Runtime::RunFixedTickStages(StageTimes& Stages) {
    // Engine and game systems run from the SystemScheduler (RegisterEngineSystems), every fixed-tick stage in order.
    world::SystemContext SystemContext{.TargetWorld = &Self->ActiveWorld};
    for (const world::SystemStage Stage : world::StagesOf<world::SystemStage>) {
        if (!world::IsFixedTickStage(Stage)) {
            continue;
        }
        if (!RunSystemStage(Stage, SystemContext)) {
            return false;
        }
        Stages.Lap(Stage);
    }
    return true;
}

bool Runtime::RunSystemStage(world::SystemStage Stage, world::SystemContext& Context) {
    if (Self->Systems.RunStage(Stage, Context)) {
        return true;
    }
    // The scheduler logged why a schedule does not build; the other cause is a stage started from inside a stage.
    PLANA_LOG_ERROR(
        Runtime,
        "Stage {} did not run on frame {} (tick {}): the system schedule does not build or a stage is already running; "
        "the frame stops",
        core::EnumName(Stage),
        Self->Stats.FramesExecuted,
        Self->Stats.SimTicksExecuted
    );
    return false;
}

void Runtime::DropUntakenRequests(u64 Tick) {
    // A request no system took for a whole tick has no running consumer: drop it (World::EndRequestTick).
    for (const world::World::UntakenRequests& Untaken : Self->ActiveWorld.EndRequestTick()) {
        if (Self->ReportedUntakenRequests.insert(Untaken.TypeName).second) {
            PLANA_LOG_WARN(
                Runtime,
                "Dropped {} {} no system took by the end of tick {}: nothing consumes it (consumer disabled or not "
                "registered; logged once per type)",
                Untaken.Count,
                Untaken.TypeName,
                Tick
            );
        }
    }
}

void Runtime::SetRenderInterpolation(FrameContext& Context, const FrameClock& Clock, const FixedTicksResult& Ticks) {
    Self->ActiveWorld.SetResource(
        world::FrameTime{
            .Frame = Context.FrameIndex,
            .DeltaSec = Clock.FrameDeltaSec,
            .GameDeltaSec = Ticks.GameDeltaSec,
            .InterpolationAlpha = Ticks.InterpolationAlpha,
            .LatestTick = Self->Stats.SimTicksExecuted,
        }
    );
    UpdateDrawnCameraInput(Context.Input, Ticks.InterpolationAlpha);
    Context.SimTick = Self->Stats.SimTicksExecuted;
    Context.InterpolationAlpha = Ticks.InterpolationAlpha;
}

void Runtime::UpdateDrawnCameraInput(const platform::InputFrame& Input, f64 InterpolationAlpha) {
    // Look input no tick has taken yet, for the rig camera drawn this frame: the latched mouse, and the right stick
    // held for the elapsed part of the next tick (zero when the frame shows the latest tick).
    gameplay::DrawnCameraInput Drawn{.FreeFlyMovesPerFrame = FreeFlyMovesPerFrame()};
    if (InterpolationAlpha < 1.0) {
        platform::InputFrame LookInput = Input;
        LookInput.LookDelta = Self->Latch.RigLookDelta;
        LookInput.DeltaSec = static_cast<f32>(Self->Config.GetFixedTimestepSec() * InterpolationAlpha);
        LookInput.HasGamepadAnalog = LookInput.HasGamepadAnalog && LookInput.DeltaSec > 0.0f;
        Drawn.PendingLook = platform::InputActionMap::ResolveLookDelta(
            Self->ActiveWorld.GetTuning<platform::InputBindingsParams>(),
            LookInput
        );
    }
    Self->ActiveWorld.SetResource(Drawn);
}

bool Runtime::FreeFlyMovesPerFrame() const noexcept {
    return Self->FreeCameraEnabled && !Self->ExtractConfig.DeterministicClock;
}

bool Runtime::RunFrameStages(const FrameContext& Context, StageTimes& Stages) {
    Stages.Restart();
    {
        PLANA_PROFILE_SCOPE("Stage::FrameUpdate");
        world::SystemContext FrameSystemContext{.TargetWorld = &Self->ActiveWorld};
        if (!RunSystemStage(world::SystemStage::FrameUpdate, FrameSystemContext)) {
            return false;
        }
    }
    Stages.Lap(world::SystemStage::FrameUpdate);
    {
        PLANA_PROFILE_SCOPE("Stage::Extract");
        world::SystemContext ExtractSystemContext{.TargetWorld = &Self->ActiveWorld};
        if (!RunSystemStage(world::SystemStage::Extract, ExtractSystemContext)) {
            return false;
        }
        RunFrameHooks(FrameHookPoint::BeforeRender, Context);
        RunUiFrame(Context.FrameDeltaSec);
    }
    Stages.Lap(world::SystemStage::Extract);

    {
        PLANA_PROFILE_SCOPE("Stage::Render");
        const bool ReleaseUnusedAssets = std::exchange(Self->ReleaseAssetsAfterNextFrame, false);
        if (IsGraphicsActive()) {
            render::GpuAssetCache& Cache = Self->RendererLayer->GetGpuAssetCache();
            if (ReleaseUnusedAssets) {
                Cache.MarkAllUnused();
            }
            if (!Self->RendererLayer->RenderFrame(false)) {
                PLANA_LOG_ERROR(Runtime, "Renderer::RenderFrame failed on frame {}", Context.FrameIndex);
                return false;
            }
            // The particle counts this frame read back are Inspect telemetry of the particle service.
            std::vector<particles::ParticleLiveCount> Counts;
            for (const render::RenderParticleLiveCount& Count : Self->RendererLayer->GetParticleLiveCounts()) {
                Counts.push_back(particles::ParticleLiveCount{.RenderKey = Count.Key, .LiveParticles = Count.Live});
            }
            if (auto* const Instances = Self->ActiveWorld.TryGetResource<particles::ParticleInstances>()) {
                particles::ParticleSimulation::SetLiveParticleCounts(*Instances, Counts);
            }
            if (ReleaseUnusedAssets) {
                (void)Cache.ReleaseUnused(CollectWorldAssetPaths(Self->ActiveWorld));
            }
        }
        if (ReleaseUnusedAssets) {
            (void)Self->Assets.CollectUnreferenced();
        }
    }
    Stages.Lap(world::SystemStage::Render);
    return true;
}

void Runtime::RecordFrameStats(f64 FrameWallMs, const FrameClock& Clock, const StageTimes& Stages) {
    RuntimeStats& Stats = Self->Stats;
    ++Stats.FramesExecuted;
    Stats.LastFrameTimeMs = FrameWallMs;
    if (Clock.Timed) {
        ++Stats.TimedFrames;
        Stats.TotalWallTimeMs += FrameWallMs;
        Stats.MaxFrameTimeMs = std::max(Stats.MaxFrameTimeMs, FrameWallMs);
        if (FrameWallMs > GetLongFrameThresholdMs()) {
            ++Stats.LongFrames;
        }
        Stats.AverageFrameTimeMs = Stats.TotalWallTimeMs / static_cast<f64>(Stats.TimedFrames);
    }
    for (const world::SystemStage Stage : world::StagesOf<world::SystemStage>) {
        RecordStageDuration(Stage, Stages.Ms[static_cast<usize>(Stage)], Clock.Timed);
    }
    PLANA_PROFILE_PLOT("FrameWallMs", FrameWallMs);
}

void Runtime::RecordTickDuration(f64 TickMs, bool IsTimedFrame) noexcept {
    RuntimeStats& Stats = Self->Stats;
    Stats.LastTickTimeMs = TickMs;
    if (!IsTimedFrame) {
        return;
    }
    ++Stats.TimedTicks;
    Stats.TotalTickTimeMs += TickMs;
    Stats.MaxTickTimeMs = std::max(Stats.MaxTickTimeMs, TickMs);
    Stats.AverageTickTimeMs = Stats.TotalTickTimeMs / static_cast<f64>(Stats.TimedTicks);
}

void Runtime::RecordDroppedSimTime(f64 DroppedSec) {
    if (!(DroppedSec > 0.0)) {
        return;
    }
    if (Self->Stats.FramesWithDroppedSimTime == 0u) {
        PLANA_LOG_WARN(
            Runtime,
            "Simulation fell behind: a frame owed more than {} fixed ticks, so {:.1f} ms of game time was dropped and "
            "the game plays slower than real time while this lasts (logged once; Inspect stats.ticks)",
            Self->Config.MaxTicksPerFrame,
            DroppedSec * 1000.0
        );
    }
    Self->Stats.DroppedSimTimeSec += DroppedSec;
    ++Self->Stats.FramesWithDroppedSimTime;
}

void Runtime::RecordRenderInterpolation() {
    world::World& World = Self->ActiveWorld;
    World.SyncTransforms();
    std::vector<world::EntityId> Missing;
    std::as_const(World).Each<world::GlobalTransformComponent>(
        [&](world::EntityId Entity, const world::GlobalTransformComponent& /*Transform*/) {
            if (!World.Has<world::GlobalTransformRuntimeComponent>(Entity)) {
                Missing.push_back(Entity);
            }
        }
    );
    for (const world::EntityId Entity : Missing) {
        (void)World.AddOrReplace<world::GlobalTransformRuntimeComponent>(RuntimeWrite, Entity);
    }
    const u64 Tick = Self->Stats.SimTicksExecuted;
    World.Each<world::GlobalTransformRuntimeComponent>(
        RuntimeWrite,
        [&](world::EntityId Entity, world::GlobalTransformRuntimeComponent& Previous) {
            const auto* Current = std::as_const(World).TryGet<world::GlobalTransformComponent>(Entity);
            if (Current == nullptr) {
                // Lost its Transform: nothing to blend; a stale Tick keeps the record unused.
                Previous.Tick = std::numeric_limits<u64>::max();
                return;
            }
            const auto* Camera = std::as_const(World).TryGet<world::CameraComponent>(Entity);
            Previous.Position = Current->Position;
            Previous.Rotation = Current->Rotation;
            Previous.Scale = Current->Scale;
            Previous.TeleportSerial = Current->TeleportSerial;
            Previous.CameraCutSerial = Camera != nullptr ? Camera->CutSerial : 0u;
            Previous.Tick = Tick;
            // A LeaderPose follower shows its leader's pose, which the leader's own record holds.
            const auto* Shown = std::as_const(World).TryGet<anim::SkinnedMeshRuntimeComponent>(Entity);
            if (Shown != nullptr && !Shown->ShowsLeaderPose) {
                Previous.SkinningMatrices.assign(Shown->SkinningMatrices.begin(), Shown->SkinningMatrices.end());
            } else {
                Previous.SkinningMatrices.clear();
            }
        }
    );
}

f64 Runtime::ComputeInterpolationAlpha(f64 StepperAlpha, bool DeterministicClock) const noexcept {
    // Paused: the latest tick stays on screen (no wobble between two frozen ticks). Deterministic clock with one tick
    // per frame: each frame shows the tick it ran, as captures and golden images expect.
    if (Self->SimulationPaused) {
        return 1.0;
    }
    if (DeterministicClock && !(Self->Config.DeterministicFrameDeltaSec > 0.0)) {
        return 1.0;
    }
    return std::clamp(StepperAlpha, 0.0, 1.0);
}

void Runtime::RecordStageDuration(world::SystemStage Stage, f64 DurationMs, bool IsTimedFrame) noexcept {
    const auto Index = static_cast<usize>(Stage);
    if (Index >= Self->Stats.StageTimings.size()) {
        return;
    }
    StageTimingStats& Entry = Self->Stats.StageTimings[Index];
    Entry.LastMs = DurationMs;
    if (!IsTimedFrame) {
        return;
    }
    Entry.TotalMs += DurationMs;
    Entry.MaxMs = std::max(Entry.MaxMs, DurationMs);
    if (Self->Stats.TimedFrames > 0) {
        Entry.AverageMs = Entry.TotalMs / static_cast<f64>(Self->Stats.TimedFrames);
    }
}

}  // namespace plana::runtime
