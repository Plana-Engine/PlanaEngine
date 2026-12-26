#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "RuntimeImpl.h"
#include "SequenceSystems.h"
#include "plana/audio/AudioPacer.h"
#include "plana/core/Assert.h"
#include "plana/core/EngineRates.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/core/ScopeExit.h"
#include "plana/gameplay/CameraRig.h"
#include "plana/gameplay/Player.h"
#include "plana/navigation/Navigation.h"
#include "plana/platform/InputPrompt.h"
#include "plana/render/GpuAssetCache.h"
#include "plana/runtime/InputTickLog.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/InputPrompts.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace plana::runtime {

namespace {

// Keeps to the schedule, so a sleep that takes too long shortens the next one; a late frame moves the schedule.
void WaitForNextFrame(std::chrono::steady_clock::time_point& NextFrame, f64 FrameSec) {
    std::this_thread::sleep_until(NextFrame);
    const std::chrono::duration<f64> Frame(FrameSec);
    const auto Step = std::chrono::duration_cast<std::chrono::steady_clock::duration>(Frame);
    NextFrame = std::max(NextFrame + Step, std::chrono::steady_clock::now());
}

// A key stays taken until the frame that lets it go has passed, or until it is pressed again.
void ForgetTakenKeys(const platform::InputFrame& Input, platform::KeySet& Taken) {
    platform::KeySet HeldOrLetGo = Input.KeysDown;
    HeldOrLetGo.AddAll(Input.KeysReleased);
    const platform::KeySet Gone = Taken.Without(HeldOrLetGo);
    Taken = Taken.Without(Gone).Without(Input.KeysPressed);
}

}  // namespace

struct Runtime::Impl::FrameClock {
    f64 FrameDeltaSec = 0.0;
    bool Deterministic = false;
    bool Timed = false;
};

struct Runtime::Impl::StageTimes {
    std::array<f64, world::StageCount<world::SystemStage>> Ms{};
    core::Timer Timer;

    void Restart() noexcept {
        Timer.Reset();
    }
    void Lap(world::SystemStage Stage) noexcept {
        Ms[static_cast<usize>(Stage)] += Timer.LapSec() * 1000.0;
    }
};

struct Runtime::Impl::TickPace {
    f64 FastForward = 1.0;
    f64 SlowMotion = 1.0;
    bool Replaying = false;
};

struct Runtime::Impl::TickTime {
    f64 DeltaSec = 0.0;
    f64 Speed = 1.0;
    bool ReplayCatchingUp = false;
    bool PausedByGame = false;
};

struct Runtime::Impl::FixedTicksResult {
    f64 InterpolationAlpha = 1.0;
    f64 GameDeltaSec = 0.0;
};

core::Result<FrameEnd> Runtime::StepFrame() {
    PLANA_PROFILE_SCOPE("Runtime::StepFrame");
    core::Result<FrameEnd> Ended = Self->RunFrame();
    if (!Ended) {
        PLANA_LOG_ERROR(
            "Frame {} (tick {}) failed: {}",
            Self->Stats.FramesExecuted,
            Self->Stats.SimTicksExecuted,
            Ended.error().Message
        );
    }
    return Ended;
}

core::Result<FrameEnd> Runtime::Impl::RunFrame() {
    if (!Initialized) {
        return core::Fail(core::ErrorCode::Internal, "the runtime is not initialized");
    }
    if (PlatformLayer.ShouldQuit() || !RunBoundaryHooks()) {
        return FrameEnd::Quit;
    }
    const core::Timer StepWallTimer;
    const FrameClock Clock = AdvanceFrameClock();
    StageTimes Stages;
    std::optional<FrameContext> Context = BeginFrame(Clock, Stages);
    if (!Context.has_value()) {
        return FrameEnd::Quit;
    }
    EndPreviewBeforePlay();
    ReceiveMultiplayer(Clock.FrameDeltaSec);
    core::Result<FixedTicksResult> Ticks = RunFixedTicks(*Context, Clock, Stages);
    SendMultiplayer();
    if (!Ticks) {
        return core::Fail(std::move(Ticks).error());
    }
    SetRenderInterpolation(*Context, Clock, *Ticks);
    if (core::Result<void> Ran = RunFrameStages(*Context, Stages); !Ran) {
        return core::Fail(std::move(Ran).error());
    }
    RecordFrameStats(StepWallTimer.ElapsedMs(), Clock, Stages);
    ApplyPendingGameQuit();
    PLANA_PROFILE_FRAME();
    return PlatformLayer.ShouldQuit() ? FrameEnd::Quit : FrameEnd::Continue;
}

bool Runtime::Impl::RunBoundaryHooks() {
    if (InBoundaryHook || BoundaryHooks.empty()) {
        return true;
    }
    const core::ScopeExit ClearBoundaryFlag([this] {
        InBoundaryHook = false;
    });
    InBoundaryHook = true;
    const std::vector<BoundaryHookEntry> HooksCopy = BoundaryHooks;
    for (const BoundaryHookEntry& Entry : HooksCopy) {
        if (Entry.Hook) {
            Entry.Hook();
        }
    }
    return !PlatformLayer.ShouldQuit();
}

Runtime::Impl::FrameClock Runtime::Impl::AdvanceFrameClock() {
    const f64 MeasuredDeltaSec = FrameTimer.LapSec();
    const bool Deterministic = Config.DeterministicClock && (Config.Mode == RuntimeMode::Headless);
    const bool UsePacer = !Deterministic && Config.Mode == RuntimeMode::Window && Config.EnableVSync;
    f64 FrameDeltaSec = MeasuredDeltaSec;
    if (Audio.IsDeviceRunning() && !Audio.IsOutputSuspended()) {
        const f64 TickFrames = Config.GetFixedTimestepSec() * static_cast<f64>(core::AudioSampleRateHz);
        const audio::AudioPacerConfig PacerConfig{
            .TargetBufferedFrames = audio::ComputeTargetBufferedFrames(Config.GetFixedTimestepSec()),
            .DeadZoneFrames = UsePacer ? static_cast<u32>(TickFrames) : 0u,
        };
        FrameDeltaSec *= audio::ComputeAudioPaceScale(Audio.GetOutputBufferedFrames(), PacerConfig);
    }
    if (FrameRecording.has_value()) {
        FrameDeltaSec = FrameRecording->FrameSec;
        if (Config.Mode == RuntimeMode::Window) {
            WaitForNextFrame(FrameRecording->NextFrame, FrameDeltaSec);
        }
    } else if (Deterministic) {
        FrameDeltaSec = Config.GetDeterministicFrameSec();
        if (Multiplayer.RunsInRealTime) {
            WaitForNextFrame(Multiplayer.NextFrame, FrameDeltaSec);
        }
    } else if (UsePacer) {
        FrameDeltaSec = Pacer.Advance(FrameDeltaSec);
    }
    return FrameClock{
        .FrameDeltaSec = FrameDeltaSec,
        .Deterministic = Deterministic,
        .Timed = Stats.FramesExecuted + 1u > Config.TimingWarmupFrames,
    };
}

std::optional<FrameContext> Runtime::Impl::BeginFrame(const FrameClock& Clock, StageTimes& Stages) {
    Stages.Restart();
    PollHotReloadIfDue();
    const platform::InputFrame Input =
        PlatformLayer.PollEvents(Stats.SimTicksExecuted, static_cast<f32>(Clock.FrameDeltaSec));
    if (Input.QuitRequested) {
        return std::nullopt;
    }

    // A person who plugs headphones in comes back to the window after that.
    const bool HasFocus = PlatformLayer.HasWindowFocus();
    if (const bool HadFocus = std::exchange(HadWindowFocus, HasFocus);
        HasFocus && !HadFocus && !Audio.IsDeviceRunning() && StartAudioDevice().has_value()) {
        PLANA_LOG_INFO("Audio output: {}", Audio.IsDeviceRunning() ? "started" : "off");
    }
    if (Config.Mode == RuntimeMode::Window &&
        (PlatformLayer.GetWindowWidth() == 0 || PlatformLayer.GetWindowHeight() == 0)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(8));
    }

    FrameContext Context{
        .FrameIndex = Stats.FramesExecuted,
        .SimTick = Stats.SimTicksExecuted,
        .FixedDeltaSec = Config.GetFixedTimestepSec(),
        .FrameDeltaSec = Clock.FrameDeltaSec,
        .InterpolationAlpha = 0.0,
        .Input = Input,
    };
    RunFrameHooks(FrameHookPoint::BeforeTicks, Context);
    ActiveWorld.ApplyCommands();
    Context.Input = PlatformLayer.TakeGameInput(Input);
    UpdateInputPrompts(Context.Input);
    ForgetTakenKeys(Context.Input, TakenKeys);
    HandleUiInput(Context.Input);
    LatchFrameInput(Context.Input, Input, Clock);
    Pointer = FindPointer(Context.Input);
    Stages.Lap(world::SystemStage::Input);
    return Context;
}

void Runtime::Impl::UpdateInputPrompts(const platform::InputFrame& Input) {
    LastInputDevice = platform::ResolveInputDevice(Input, LastInputDevice);
    const platform::GamepadFamily Family = PlatformLayer.GetGamepadFamily();
    const core::StringId Context = Owner.GetInputContext();
    const u64 BindingsRevision = ActiveWorld.GetTuningRevision<platform::InputBindingsParams>();
    const u64 ImagesRevision = ActiveWorld.GetTuningRevision<platform::InputPromptParams>();
    if (const auto* Built = ActiveWorld.TryGetResource<world::InputPrompts>(); Built != nullptr &&
        Built->Device == LastInputDevice && Built->Family == Family && InputPromptContext == Context &&
        InputPromptBindingsRevision == BindingsRevision && InputPromptImagesRevision == ImagesRevision) {
        return;
    }
    InputPromptContext = Context;
    InputPromptBindingsRevision = BindingsRevision;
    InputPromptImagesRevision = ImagesRevision;
    world::InputPrompts Prompts{
        .Device = LastInputDevice,
        .Family = Family,
    };
    for (auto& [Action, Image] : platform::ResolveActionImages(
             ActiveWorld.GetTuning<platform::InputBindingsParams>(),
             Context,
             ActiveWorld.GetTuning<platform::InputPromptParams>(),
             LastInputDevice,
             Family
         )) {
        Prompts.ActionImages.emplace(Action, std::move(Image));
    }
    ActiveWorld.SetResource(std::move(Prompts));
}

void Runtime::Impl::PollHotReloadIfDue() {
    PLANA_PROFILE_SCOPE("Stage::Input");
    const u32 PollIntervalMs =
        Config.HotReloadPollIntervalMs.value_or((Config.Mode == RuntimeMode::Headless) ? 0u : 100u);
    if (!FullReloadRequested && PollIntervalMs != 0u &&
        HotReloadPollTimer.ElapsedMs() < static_cast<f64>(PollIntervalMs)) {
        return;
    }
    HotReloadPollTimer.Reset();
    if (FullReloadRequested) {
        for (const std::unique_ptr<AssetRecooker>& Recooker : {std::cref(GameRecooker), std::cref(EngineRecooker)}) {
            if (Recooker != nullptr) {
                Recooker->RetryFailed();
            }
        }
    }
    UpdateAssetRecook();
    const u32 Reloaded = Owner.PollHotReload() + Owner.PollShaderHotReload();
    if (!FullReloadRequested) {
        return;
    }
    FullReloadRequested = false;
    u32 ManifestsReloaded = 0;
    for (const std::string& ManifestPath : WatchedManifestLogicalPaths) {
        if (const core::Result<void> Manifest = Assets.ReloadManifest(ManifestPath)) {
            ++ManifestsReloaded;
        } else {
            PLANA_LOG_WARN("Reload all kept the old asset manifest: {}", Manifest.error().Message);
        }
    }
    FullReloadCount = Reloaded;
    PLANA_LOG_INFO(
        "Reload all: {} changed file(s) reloaded, {} asset manifest(s) reloaded",
        Reloaded,
        ManifestsReloaded
    );
}

void Runtime::Impl::LatchViewerFrameInput(
    platform::InputFrame& Input,
    const platform::InputFrame& Devices,
    const FrameClock& Clock
) {
    UpdateFlightMouseLock(Devices);
    UpdateActiveCamera();
    if (!Clock.Deterministic && FreeCameraEnabled) {
        ApplyFreeCameraInput(Devices, std::clamp(Clock.FrameDeltaSec, 0.0, 0.1));
    }
    AccumulatedLookDelta = core::Vec2{0.0f, 0.0f};
    RightMouseLooking = false;
    if (!Input.Injected) {
        Input.ClearControls();
        Latch.Reset();
        return;
    }
    Latch.Accumulate(Input, true);
}

void Runtime::Impl::LatchFrameInput(
    platform::InputFrame& Input,
    const platform::InputFrame& Devices,
    const FrameClock& Clock
) {
    if (ViewerCamera.Enabled) {
        LatchViewerFrameInput(Input, Devices, Clock);
        return;
    }
    const bool InputSuppressed = (SimulationInputSuppressed || IsSceneLoading()) && !Input.ForGame;
    if (InputSuppressed) {
        Input.ClearControls();
        Latch.Reset();
    }

    UpdateMouseLock(Input);
    Input.HideHeldKeys(TakenKeys);
    const bool MouseLocked = PlatformLayer.IsMouseLocked();
    const world::EntityId Camera = UpdateActiveCamera();
    const bool FreeCameraLooking = FreeCameraEnabled && ActiveWorld.Has<world::FreeFlyCameraComponent>(Camera) &&
        platform::InputActionMap::IsContextActionDown(
                                       ActiveWorld.GetTuning<platform::InputBindingsParams>(),
                                       platform::FreeCameraInputContext,
                                       "fly_look"_id,
                                       Input
        );
    Latch.Accumulate(Input, !InputSuppressed && (Input.Injected || MouseLocked));

    if (FreeCameraLooking) {
        AccumulatedLookDelta += Input.LookDelta;
        RightMouseLooking = true;
    } else {
        AccumulatedLookDelta = core::Vec2{0.0f, 0.0f};
        RightMouseLooking = false;
    }

    if (!Clock.Deterministic && FreeCameraEnabled && !InputSuppressed) {
        platform::InputFrame CameraInput = Input;
        if (!RightMouseLooking) {
            CameraInput.LookDelta = core::Vec2{0.0f, 0.0f};
        }
        AccumulatedLookDelta = core::Vec2{0.0f, 0.0f};
        ApplyFreeCameraInput(CameraInput, std::clamp(Clock.FrameDeltaSec, 0.0, 0.1));
    }
}

u32 Runtime::Impl::GetTicksThisFrame(u32 ClockTicks) const noexcept {
    if (SimulationPaused && PendingSimulationSteps > 0) {
        return 1;  // one requested step a frame, whatever the clock says: a frame of input reaches exactly one tick
    }
    if (!Replay.IsRunning()) {
        return ClockTicks;
    }
    return SimulationPaused ? 0u : GetReplayTicksThisFrame(ClockTicks);
}

core::Result<Runtime::Impl::FixedTicksResult> Runtime::Impl::RunFixedTicks(
    FrameContext& Context,
    const FrameClock& Clock,
    StageTimes& Stages
) {
    if (HoldsSceneTicks()) {
        Stats.LastFrameTicks = 0;
        return FixedTicksResult{};
    }
    const bool Replaying = Replay.IsRunning();
    const TickPace Pace{
        .FastForward = Clock.Deterministic ? 1.0
            : Replaying                    ? PlaySpeed
                                           : std::max(1.0, PlaySpeed),
        .SlowMotion = std::min(1.0, PlaySpeed),
        .Replaying = Replaying,
    };
    const core::FixedStepResult StepResult = Stepper.Advance(Clock.FrameDeltaSec * Pace.FastForward);
    const u32 TickCount = GetTicksThisFrame(StepResult.Ticks);
    RecordDroppedSimTime(StepResult.DroppedSec);
    u32 TicksRun = 0;
    f64 TickGameTimeSec = 0.0;
    f64 LastTickSec = 0.0;
    const bool CatchingUp = Replaying && IsReplayCatchingUp();
    for (u32 TickOffset = 0; TickOffset < TickCount; ++TickOffset) {
        PLANA_PROFILE_SCOPE("Runtime::FixedTick");
        const core::Timer TickTimer;
        if (CatchingUp && TicksRun > 0) {
            if (core::Result<void> Updated = RunUndrawnFrameUpdate(Context.FrameIndex, LastTickSec); !Updated) {
                return core::Fail(std::move(Updated).error());
            }
        }
        core::Result<f64> TickDeltaSec = RunFixedTick(Context, Clock, Pace, TickOffset, Stages);
        if (!TickDeltaSec) {
            return core::Fail(std::move(TickDeltaSec).error());
        }
        TickGameTimeSec += *TickDeltaSec;
        LastTickSec = *TickDeltaSec;
        ++TicksRun;
        RecordTickDuration(TickTimer.ElapsedMs(), Clock.Timed);
        if (HoldsSceneTicks()) {
            break;
        }
    }
    Stats.LastFrameTicks = TicksRun;
    Stats.MaxFrameTicks = std::max(Stats.MaxFrameTicks, TicksRun);

    FinishReplayIfDone();

    return FixedTicksResult{
        .InterpolationAlpha = Replaying ? 1.0 : ComputeInterpolationAlpha(StepResult.Alpha, Clock.Deterministic),
        .GameDeltaSec = CatchingUp      ? LastTickSec
            : Replaying || IsTimeHeld() ? TickGameTimeSec
                                        : Clock.FrameDeltaSec * Pace.FastForward * Pace.SlowMotion,
    };
}

void Runtime::Impl::PrepareFirstTick(bool Starts) {
    const u64 EditCount = SceneEdits.GetRecordCount();
    auto& Navigation = *ActiveWorld.TryGetResource<navigation::NavigationState>();
    if (!Navigation.IsBuilt()) {
        NavigationEditCount = EditCount;
    }
    if (!Starts) {
        return;
    }
    // A scene made empty has no player until it is played.
    JoinLocalPlayer(0);
    if (NavigationEditCount != EditCount) {
        Navigation.Reset();
    }
}

// A replay that catches up draws one frame for many ticks. What moves per frame (particles) still takes every tick.
core::Result<void> Runtime::Impl::RunUndrawnFrameUpdate(u64 FrameIndex, f64 TickSec) {
    ActiveWorld.SetResource(
        world::FrameTime{
            .Frame = FrameIndex,
            .DeltaSec = TickSec,
            .GameDeltaSec = TickSec,
            .LatestTick = Stats.SimTicksExecuted,
            .SceneStarted = SceneStarted,
        }
    );
    world::SystemContext SystemContext{.TargetWorld = &ActiveWorld};
    return RunSystemStage(world::SystemStage::FrameUpdate, SystemContext);
}

core::Result<f64> Runtime::Impl::RunFixedTick(
    FrameContext& Context,
    const FrameClock& Clock,
    const TickPace& Pace,
    u32 TickOffset,
    StageTimes& Stages
) {
    const bool SteppingWhilePaused = SimulationPaused && PendingSimulationSteps > 0;
    if (SteppingWhilePaused) {
        --PendingSimulationSteps;
    }
    const bool TickPaused = SimulationPaused && !SteppingWhilePaused;
    const f64 Speed = TickPaused ? 0.0 : Pace.SlowMotion;
    TickTime Time{
        .DeltaSec = std::max(0.0, Config.GetFixedTimestepSec() * Speed),
        .Speed = Speed,
    };
    BeginSceneTick();
    Context.SimTick = Stats.SimTicksExecuted;
    Context.Input.Tick = Context.SimTick;
    Context.Input.DeltaSec = static_cast<f32>(Config.GetFixedTimestepSec());

    Stages.Restart();
    BeginMultiplayerTick();
    gameplay::PlayerInputs TickInputs = ResolveTickInput(Context.Input, Clock, Pace, TickOffset, Time);

#if !defined(NDEBUG) || defined(PLANA_ENABLE_ASSERTS)
    if (const std::string RuleErrors = ActiveWorld.RecheckComponentRules(); !RuleErrors.empty()) {
        PLANA_ASSERT(false, "entities break component rules:\n{}", RuleErrors);
    }
#endif
    PublishTickResources(Context.SimTick, Clock, Pace, Time, std::move(TickInputs));
    if (core::Result<void> Ran = RunFixedTickStages(Stages); !Ran) {
        return core::Fail(std::move(Ran).error());
    }
    EndMultiplayerTick();
    FinishPreviewSeek();
    TakeTickEndRequests();
    DropUntakenRequests(Context.SimTick);
    ApplyPendingSaveGame();
    WritePlayerSettingsIfChanged();
    ApplyPendingSceneLoad();
    AnswerSaveSlotRequests();
    ApplyPendingUiScreens();

    Context.Input.ClearKeyTransitions();
    ++Stats.SimTicksExecuted;
    CaptureKeyframeIfDue();
    return Time.DeltaSec;
}

gameplay::PlayerInputs Runtime::Impl::EvaluatePlayerInputs(const platform::InputFrame& Input, core::Vec2 RigLookDelta) {
    const auto& Bindings = ActiveWorld.GetTuning<platform::InputBindingsParams>();
    const u64 Revision = ActiveWorld.GetTuningRevision<platform::InputBindingsParams>();
    gameplay::PlayerInputs Inputs;
    for (u32 Slot = 0; Slot < LocalPlayers; ++Slot) {
        platform::InputFrame Own = LocalPlayers > 1u ? Input.ForLocalPlayer(Slot) : Input;
        Own.LookDelta = Slot == 0u ? RigLookDelta : core::Vec2{0.0f, 0.0f};
        Inputs.Slots[Slot] = InputActions[Slot].Evaluate(
            Bindings,
            Revision,
            gameplay::InputContextOf(ActiveWorld, Slot),
            Own,
            Slot == 0u ? Pointer : std::nullopt
        );
        InputTickLog::ClearNegativeZeros(Inputs.Slots[Slot]);
    }
    return Inputs;
}

gameplay::PlayerInputs Runtime::Impl::ResolveTickInput(
    platform::InputFrame& Input,
    const FrameClock& Clock,
    const TickPace& Pace,
    u32 TickOffset,
    TickTime& InOutTime
) {
    core::Vec2 TickRigLookDelta{0.0f, 0.0f};
    if (TickOffset == 0) {
        TickRigLookDelta = Latch.ConsumeInto(Input);
    } else {
        Input.ClearKeyTransitions();
        Input.ScrollDelta = 0.0f;
    }

    UpdateActiveCamera();
    if (Clock.Deterministic) {
        if (TickOffset == 0 && RightMouseLooking) {
            Input.LookDelta = AccumulatedLookDelta;
            AccumulatedLookDelta = core::Vec2{0.0f, 0.0f};
        } else {
            Input.LookDelta = core::Vec2{0.0f, 0.0f};
        }
        if (FreeCameraEnabled) {
            ApplyFreeCameraInput(Input, Config.GetFixedTimestepSec());
        }
    } else {
        Input.LookDelta = core::Vec2{0.0f, 0.0f};
    }

    gameplay::PlayerInputs TickInputs = EvaluatePlayerInputs(Input, TickRigLookDelta);
    if (Pace.Replaying) {
        InOutTime.ReplayCatchingUp = IsReplayCatchingUp();
        ReadReplayTick(TickInputs, InOutTime.DeltaSec);
        InOutTime.Speed = InOutTime.DeltaSec / Config.GetFixedTimestepSec();
    }
    if (!SceneStarted) {
        PrepareFirstTick(InOutTime.DeltaSec > 0.0);
    }
    RecordTickInput(TickInputs, InOutTime.DeltaSec);
    if (Owner.IsGamePaused() && InOutTime.DeltaSec > 0.0) {
        InOutTime.DeltaSec = 0.0;
        InOutTime.PausedByGame = true;
    }
    SceneStarted = SceneStarted || InOutTime.DeltaSec > 0.0 || InOutTime.PausedByGame;
    return TickInputs;
}

void Runtime::Impl::PublishTickResources(
    u64 Tick,
    const FrameClock& Clock,
    const TickPace& Pace,
    const TickTime& Time,
    gameplay::PlayerInputs&& TickInputs
) {
    ActiveWorld.ClearMessages();
    WriteSceneReadyIfDue(Time.DeltaSec);
    for (u32 Slot = 0; Slot < gameplay::MaxPlayerSlots; ++Slot) {
        if (std::optional<platform::ResolvedInputActions> Submitted =
                std::exchange(SubmittedPlayerInputs[Slot], std::nullopt)) {
            TickInputs.Slots[Slot] = *std::move(Submitted);
        }
    }
    if (Sequences.LocksPlayerInput(ActiveWorld)) {
        TickInputs = gameplay::PlayerInputs{};
    }
    ActiveWorld.SetResource(std::move(TickInputs));
    const f64 StepSec = Config.GetFixedTimestepSec();
    StopPreviewAtEnd(StepSec * Pace.SlowMotion);
    const bool PreviewPlays = Preview.has_value() && Preview->Playing;
    const f64 Speed = PreviewPlays ? Pace.SlowMotion : Time.Speed;
    ActiveWorld.SetResource(
        world::FixedTime{
            .Tick = Tick,
            .StepSec = StepSec,
            .DeltaSec = static_cast<f32>(PreviewPlays ? StepSec * Speed : Time.DeltaSec),
            .Speed = Speed,
            .RealTime =
                std::abs(Speed - 1.0) < 1.0e-6 && std::abs(Pace.FastForward - 1.0) < 1.0e-6 && !Time.ReplayCatchingUp,
            // The first tick poses what it spawns, so it waits for the animations of those.
            .Deterministic = Clock.Deterministic || IsSceneLoading(),
            .PausedByGame = Time.PausedByGame,
            .PreviewsSequence = PreviewPlays,
            .SceneStarted = SceneStarted,
        }
    );
}

core::Result<void> Runtime::Impl::RerunAnimationStage(bool WaitForAssets) {
    const world::FixedTime LatestTick = *std::as_const(ActiveWorld).TryGetResource<world::FixedTime>();
    world::FixedTime Still = LatestTick;
    Still.DeltaSec = 0.0f;
    Still.Speed = 0.0;
    Still.RealTime = false;
    Still.Deterministic = WaitForAssets;
    ActiveWorld.SetResource(Still);
    world::SystemContext Context{.TargetWorld = &ActiveWorld};
    core::Result<void> Ran = RunSystemStage(world::SystemStage::Animation, Context);
    ActiveWorld.SetResource(LatestTick);
    return Ran;
}

core::Result<void> Runtime::Impl::RunFixedTickStages(StageTimes& Stages) {
    world::SystemContext SystemContext{.TargetWorld = &ActiveWorld};
    for (const world::SystemStage Stage : world::StagesOf<world::SystemStage>) {
        if (!world::IsFixedTickStage(Stage)) {
            continue;
        }
        if (core::Result<void> Ran = RunSystemStage(Stage, SystemContext); !Ran) {
            return Ran;
        }
        Stages.Lap(Stage);
    }
    return {};
}

core::Result<void> Runtime::Impl::RunSystemStage(world::SystemStage Stage, world::SystemContext& Context) {
    core::Result<void> Ran = Systems.RunStage(Stage, Context);
    if (!Ran) {
        return core::Fail(
            std::move(Ran).error().WithContext(std::format("stage {} did not run", core::EnumName(Stage)))
        );
    }
    return {};
}

void Runtime::Impl::DropUntakenRequests(u64 Tick) {
    if (std::as_const(ActiveWorld).TryGetResource<world::FixedTime>()->IsPaused()) {
        return;
    }
    for (const world::World::UntakenRequests& Untaken : ActiveWorld.EndRequestTick()) {
        if (ReportedUntakenRequests.insert(Untaken.TypeName).second) {
            PLANA_LOG_WARN(
                "Dropped {} {} no system took by the end of tick {}: nothing consumes it (consumer disabled or not "
                "registered; logged once per type)",
                Untaken.Count,
                Untaken.TypeName,
                Tick
            );
        }
    }
}

void Runtime::Impl::SetRenderInterpolation(
    FrameContext& Context,
    const FrameClock& Clock,
    const FixedTicksResult& Ticks
) {
    ActiveWorld.SetResource(
        world::FrameTime{
            .Frame = Context.FrameIndex,
            .DeltaSec = Clock.FrameDeltaSec,
            .GameDeltaSec = Ticks.GameDeltaSec,
            .InterpolationAlpha = Ticks.InterpolationAlpha,
            .LatestTick = Stats.SimTicksExecuted,
            .SceneStarted = SceneStarted,
        }
    );
    UpdateDrawnCameraInput(Context.Input, Ticks.InterpolationAlpha);
    Context.SimTick = Stats.SimTicksExecuted;
    Context.InterpolationAlpha = Ticks.InterpolationAlpha;
}

void Runtime::Impl::UpdateDrawnCameraInput(const platform::InputFrame& Input, f64 InterpolationAlpha) {
    gameplay::DrawnCameraInput Drawn{.FreeFlyMovesPerFrame = FreeFlyMovesPerFrame()};
    if (InterpolationAlpha < 1.0 && !Sequences.LocksPlayerInput(ActiveWorld)) {
        platform::InputFrame LookInput = Input;
        LookInput.LookDelta = Latch.RigLookDelta;
        LookInput.DeltaSec = static_cast<f32>(Config.GetFixedTimestepSec() * InterpolationAlpha);
        LookInput.HasGamepadAnalog = LookInput.HasGamepadAnalog && LookInput.DeltaSec > 0.0f;
        Drawn.PendingLook = platform::InputActionMap::ResolveLookDelta(
            ActiveWorld.GetTuning<platform::InputBindingsParams>(),
            Owner.GetInputContext(),
            LookInput
        );
    }
    ActiveWorld.SetResource(Drawn);
}

bool Runtime::Impl::FreeFlyMovesPerFrame() const noexcept {
    return FreeCameraEnabled && !ExtractConfig.DeterministicClock;
}

void Runtime::Impl::RecordFrameImage() {
    render::ImageRgba8 Image;
    if (Owner.IsGraphicsActive() && FrameRecording.has_value() && RendererLayer->ReadLastFrameImage(Image)) {
        // A copy, because the hook may stop the recording that holds it.
        const FrameImageHook OnImage = FrameRecording->OnImage;
        OnImage(Image);
    }
}

core::Result<void> Runtime::Impl::RunFrameStages(const FrameContext& Context, StageTimes& Stages) {
    if (HoldsScenePicture()) {
        return RunLoadingFrame(Context);
    }
    CloseLoadingScreen();
    Stages.Restart();
    {
        PLANA_PROFILE_SCOPE("Stage::FrameUpdate");
        world::SystemContext FrameSystemContext{.TargetWorld = &ActiveWorld};
        if (core::Result<void> Ran = RunSystemStage(world::SystemStage::FrameUpdate, FrameSystemContext); !Ran) {
            return Ran;
        }
    }
    Stages.Lap(world::SystemStage::FrameUpdate);
    {
        PLANA_PROFILE_SCOPE("Stage::Extract");
        world::SystemContext ExtractSystemContext{.TargetWorld = &ActiveWorld};
        if (core::Result<void> Ran = RunSystemStage(world::SystemStage::Extract, ExtractSystemContext); !Ran) {
            return Ran;
        }
        RunFrameHooks(FrameHookPoint::BeforeRender, Context);
        RunUiFrame(Context.FrameDeltaSec);
    }
    Stages.Lap(world::SystemStage::Extract);

    {
        PLANA_PROFILE_SCOPE("Stage::Render");
        const bool ReleaseUnusedAssets = SceneLoading.Stage == SceneLoadStage::AwaitsFirstPicture;
        if (Owner.IsGraphicsActive()) {
            render::GpuAssetCache& Cache = RendererLayer->GetGpuAssetCache();
            if (ReleaseUnusedAssets) {
                Cache.MarkAllUnused();
            }
            core::Result<render::FrameDraw> Frame =
                RendererLayer->RenderFrame(FrameRecording.has_value(), render::CaptureSource::Viewport);
            if (!Frame) {
                return core::Fail(std::move(Frame).error().WithContext("the frame was not drawn"));
            }
            if (*Frame == render::FrameDraw::Drawn) {
                RecordFrameImage();
            }
            std::vector<particles::ParticleLiveCount> Counts;
            for (const render::RenderParticleLiveCount& Count : RendererLayer->GetParticleLiveCounts()) {
                Counts.push_back(particles::ParticleLiveCount{.RenderKey = Count.Key, .LiveParticles = Count.Live});
            }
            if (auto* const Instances = ActiveWorld.TryGetResource<particles::ParticleInstances>()) {
                particles::ParticleSimulation::SetLiveParticleCounts(*Instances, Counts);
            }
            if (ReleaseUnusedAssets) {
                Cache.ReleaseUnused(CollectWorldAssetPaths(ActiveWorld));
            }
        }
        if (ReleaseUnusedAssets) {
            Assets.CollectUnreferenced();
        }
        NoteScenePictureShown();
    }
    Stages.Lap(world::SystemStage::Render);
    return {};
}

void Runtime::Impl::RecordFrameStats(f64 FrameWallMs, const FrameClock& Clock, const StageTimes& Stages) {
    ++Stats.FramesExecuted;
    Stats.LastFrameTimeMs = FrameWallMs;
    if (Clock.Timed) {
        ++Stats.TimedFrames;
        Stats.TotalWallTimeMs += FrameWallMs;
        Stats.MaxFrameTimeMs = std::max(Stats.MaxFrameTimeMs, FrameWallMs);
        if (FrameWallMs > Owner.GetLongFrameThresholdMs()) {
            ++Stats.LongFrames;
        }
        Stats.AverageFrameTimeMs = Stats.TotalWallTimeMs / static_cast<f64>(Stats.TimedFrames);
    }
    for (const world::SystemStage Stage : world::StagesOf<world::SystemStage>) {
        RecordStageDuration(Stage, Stages.Ms[static_cast<usize>(Stage)], Clock.Timed);
    }
    if (Clock.Timed) {
        Frames.Add(MakeFrameSample(FrameWallMs, Stages));
    }
    Systems.EndTimingFrame();
    PLANA_PROFILE_PLOT("FrameWallMs", FrameWallMs);
}

FrameSample Runtime::Impl::MakeFrameSample(f64 FrameWallMs, const StageTimes& Stages) const {
    FrameSample Sample{
        .FrameIndex = Stats.FramesExecuted,
        .WallMs = FrameWallMs,
        .Ticks = Stats.LastFrameTicks,
        .StageMs = Stages.Ms,
    };
    Systems.ForEachSystemTiming([&Sample](const world::SystemDescription&, const world::SystemTiming& Timing) {
        Sample.AddSystemTime(Timing.Name, Timing.FrameMs);
    });
    return Sample;
}

void Runtime::Impl::RecordTickDuration(f64 TickMs, bool IsTimedFrame) noexcept {
    Stats.LastTickTimeMs = TickMs;
    if (!IsTimedFrame) {
        return;
    }
    ++Stats.TimedTicks;
    Stats.TotalTickTimeMs += TickMs;
    Stats.MaxTickTimeMs = std::max(Stats.MaxTickTimeMs, TickMs);
    Stats.AverageTickTimeMs = Stats.TotalTickTimeMs / static_cast<f64>(Stats.TimedTicks);
}

void Runtime::Impl::RecordDroppedSimTime(f64 DroppedSec) {
    if (!(DroppedSec > 0.0)) {
        return;
    }
    if (Stats.FramesWithDroppedSimTime == 0u) {
        PLANA_LOG_WARN(
            "Simulation fell behind: a frame owed more than {} fixed ticks, so {:.1f} ms of game time was dropped and "
            "the game plays slower than real time while this lasts (logged once; perf_inspect ticks)",
            Config.MaxTicksPerFrame,
            DroppedSec * 1000.0
        );
    }
    Stats.DroppedSimTimeSec += DroppedSec;
    ++Stats.FramesWithDroppedSimTime;
}

f64 Runtime::Impl::ComputeInterpolationAlpha(f64 StepperAlpha, bool DeterministicClock) const noexcept {
    if (IsTimeHeld() && !(Preview.has_value() && Preview->Playing)) {
        return 1.0;
    }
    if (DeterministicClock && !(Config.DeterministicFrameDeltaSec > 0.0)) {
        return 1.0;
    }
    return std::clamp(StepperAlpha, 0.0, 1.0);
}

void Runtime::Impl::RecordStageDuration(world::SystemStage Stage, f64 DurationMs, bool IsTimedFrame) noexcept {
    const auto Index = static_cast<usize>(Stage);
    if (Index >= Stats.StageTimings.size()) {
        return;
    }
    StageTimingStats& Entry = Stats.StageTimings[Index];
    Entry.LastMs = DurationMs;
    if (!IsTimedFrame) {
        return;
    }
    Entry.TotalMs += DurationMs;
    Entry.MaxMs = std::max(Entry.MaxMs, DurationMs);
    if (Stats.TimedFrames > 0) {
        Entry.AverageMs = Entry.TotalMs / static_cast<f64>(Stats.TimedFrames);
    }
}

}  // namespace plana::runtime
