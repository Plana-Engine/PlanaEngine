#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "PlayerJoin.h"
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

std::vector<std::string> CollectWorldAssetPaths(const world::World& SourceWorld) {
    std::vector<std::string> Paths;
    for (const world::EntityId Entity : SourceWorld.GetAliveEntitiesSorted()) {
        CollectAssetPaths(SourceWorld.SerializeEntity(Entity, core::FieldFilter::Saved), Paths);
    }
    std::ranges::sort(Paths);
    const auto [First, Last] = std::ranges::unique(Paths);
    Paths.erase(First, Last);
    return Paths;
}

// Keeps to the schedule, so a sleep that takes too long shortens the next one; a late frame moves the schedule.
void WaitForRecordedFrame(FrameRecordingState& Recording) {
    std::this_thread::sleep_until(Recording.NextFrame);
    const std::chrono::duration<f64> Frame(Recording.FrameSec);
    const auto Step = std::chrono::duration_cast<std::chrono::steady_clock::duration>(Frame);
    Recording.NextFrame = std::max(Recording.NextFrame + Step, std::chrono::steady_clock::now());
}

// A key stays taken until the frame that lets it go has passed, or until it is pressed again.
void ForgetTakenKeys(const platform::InputFrame& Input, platform::KeySet& Taken) {
    platform::KeySet HeldOrLetGo = Input.KeysDown;
    HeldOrLetGo.AddAll(Input.KeysReleased);
    const platform::KeySet Gone = Taken.Without(HeldOrLetGo);
    Taken = Taken.Without(Gone).Without(Input.KeysPressed);
}

}  // namespace

struct Runtime::FrameClock {
    f64 FrameDeltaSec = 0.0;
    bool Deterministic = false;
    bool Timed = false;
};

struct Runtime::StageTimes {
    std::array<f64, world::StageCount<world::SystemStage>> Ms{};
    core::Timer Timer;

    void Restart() noexcept {
        Timer.Reset();
    }
    void Lap(world::SystemStage Stage) noexcept {
        Ms[static_cast<usize>(Stage)] += Timer.LapSec() * 1000.0;
    }
};

struct Runtime::TickPace {
    f64 FastForward = 1.0;
    f64 SlowMotion = 1.0;
    bool Replaying = false;
};

struct Runtime::TickTime {
    f64 DeltaSec = 0.0;
    f64 Speed = 1.0;
    bool ReplayCatchingUp = false;
    bool PausedByGame = false;
};

struct Runtime::FixedTicksResult {
    f64 InterpolationAlpha = 1.0;
    f64 GameDeltaSec = 0.0;
};

core::Result<FrameEnd> Runtime::StepFrame() {
    PLANA_PROFILE_SCOPE("Runtime::StepFrame");
    core::Result<FrameEnd> Ended = RunFrame();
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

core::Result<FrameEnd> Runtime::RunFrame() {
    if (!Self->Initialized) {
        return core::Fail(core::ErrorCode::Internal, "the runtime is not initialized");
    }
    if (Self->PlatformLayer.ShouldQuit() || !RunBoundaryHooks()) {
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
    core::Result<FixedTicksResult> Ticks = RunFixedTicks(*Context, Clock, Stages);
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
    return Self->PlatformLayer.ShouldQuit() ? FrameEnd::Quit : FrameEnd::Continue;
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
    f64 FrameDeltaSec = MeasuredDeltaSec;
    if (Self->Audio.IsDeviceRunning() && !Self->Audio.IsOutputSuspended()) {
        const f64 TickFrames = Self->Config.GetFixedTimestepSec() * static_cast<f64>(core::AudioSampleRateHz);
        const audio::AudioPacerConfig PacerConfig{
            .TargetBufferedFrames = audio::ComputeTargetBufferedFrames(Self->Config.GetFixedTimestepSec()),
            .DeadZoneFrames = UsePacer ? static_cast<u32>(TickFrames) : 0u,
        };
        FrameDeltaSec *= audio::ComputeAudioPaceScale(Self->Audio.GetOutputBufferedFrames(), PacerConfig);
    }
    if (Self->FrameRecording.has_value()) {
        FrameDeltaSec = Self->FrameRecording->FrameSec;
        if (Self->Config.Mode == RuntimeMode::Window) {
            WaitForRecordedFrame(*Self->FrameRecording);
        }
    } else if (Deterministic) {
        FrameDeltaSec = Self->Config.GetDeterministicFrameSec();
    } else if (UsePacer) {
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
        .Input = Input,
    };
    RunFrameHooks(FrameHookPoint::BeforeTicks, Context);
    Self->ActiveWorld.ApplyCommands();
    Context.Input = Self->PlatformLayer.TakeGameInput(Input);
    UpdateInputPrompts(Context.Input);
    ForgetTakenKeys(Context.Input, Self->TakenKeys);
    HandleUiInput(Context.Input);
    LatchFrameInput(Context.Input, Input, Clock);
    Self->Pointer = FindPointer(Context.Input);
    Stages.Lap(world::SystemStage::Input);
    return Context;
}

void Runtime::UpdateInputPrompts(const platform::InputFrame& Input) {
    Self->LastInputDevice = platform::ResolveInputDevice(Input, Self->LastInputDevice);
    const platform::GamepadFamily Family = Self->PlatformLayer.GetGamepadFamily();
    const core::StringId Context = GetInputContext();
    const u64 BindingsRevision = Self->ActiveWorld.GetTuningRevision<platform::InputBindingsParams>();
    const u64 ImagesRevision = Self->ActiveWorld.GetTuningRevision<platform::InputPromptParams>();
    if (const auto* Built = Self->ActiveWorld.TryGetResource<world::InputPrompts>(); Built != nullptr &&
        Built->Device == Self->LastInputDevice && Built->Family == Family && Self->InputPromptContext == Context &&
        Self->InputPromptBindingsRevision == BindingsRevision && Self->InputPromptImagesRevision == ImagesRevision) {
        return;
    }
    Self->InputPromptContext = Context;
    Self->InputPromptBindingsRevision = BindingsRevision;
    Self->InputPromptImagesRevision = ImagesRevision;
    world::InputPrompts Prompts{
        .Device = Self->LastInputDevice,
        .Family = Family,
    };
    for (auto& [Action, Image] : platform::ResolveActionImages(
             Self->ActiveWorld.GetTuning<platform::InputBindingsParams>(),
             Context,
             Self->ActiveWorld.GetTuning<platform::InputPromptParams>(),
             Self->LastInputDevice,
             Family
         )) {
        Prompts.ActionImages.emplace(Action, std::move(Image));
    }
    Self->ActiveWorld.SetResource(std::move(Prompts));
}

void Runtime::PollHotReloadIfDue() {
    PLANA_PROFILE_SCOPE("Stage::Input");
    const u32 PollIntervalMs =
        Self->Config.HotReloadPollIntervalMs.value_or((Self->Config.Mode == RuntimeMode::Headless) ? 0u : 100u);
    if (!Self->FullReloadRequested && PollIntervalMs != 0u &&
        Self->HotReloadPollTimer.ElapsedMs() < static_cast<f64>(PollIntervalMs)) {
        return;
    }
    Self->HotReloadPollTimer.Reset();
    UpdateAssetRecook();
    const u32 Reloaded = PollHotReload() + PollShaderHotReload();
    if (!Self->FullReloadRequested) {
        return;
    }
    Self->FullReloadRequested = false;
    u32 ManifestsReloaded = 0;
    for (const std::string& ManifestPath : Self->WatchedManifestLogicalPaths) {
        if (const core::Result<void> Manifest = Self->Assets.ReloadManifest(ManifestPath)) {
            ++ManifestsReloaded;
        } else {
            PLANA_LOG_WARN("Reload all kept the old asset manifest: {}", Manifest.error().Message);
        }
    }
    PLANA_LOG_INFO(
        "Reload all: {} changed file(s) reloaded, {} asset manifest(s) reloaded",
        Reloaded,
        ManifestsReloaded
    );
}

void Runtime::LatchViewerFrameInput(
    platform::InputFrame& Input,
    const platform::InputFrame& Devices,
    const FrameClock& Clock
) {
    UpdateFlightMouseLock(Devices);
    UpdateActiveCamera();
    if (!Clock.Deterministic && Self->FreeCameraEnabled) {
        ApplyFreeCameraInput(Devices, std::clamp(Clock.FrameDeltaSec, 0.0, 0.1));
    }
    Self->AccumulatedLookDelta = core::Vec2{0.0f, 0.0f};
    Self->RightMouseLooking = false;
    if (!Input.Injected) {
        Input.ClearControls();
        Self->Latch.Reset();
        return;
    }
    Self->Latch.Accumulate(Input, true);
}

void Runtime::LatchFrameInput(
    platform::InputFrame& Input,
    const platform::InputFrame& Devices,
    const FrameClock& Clock
) {
    if (Self->ViewerCamera.Enabled) {
        LatchViewerFrameInput(Input, Devices, Clock);
        return;
    }
    const bool InputSuppressed = Self->SimulationInputSuppressed && !Input.ForGame;
    if (InputSuppressed) {
        Input.ClearControls();
        Self->Latch.Reset();
    }

    UpdateMouseLock(Input);
    Input.HideHeldKeys(Self->TakenKeys);
    const bool MouseLocked = Self->PlatformLayer.IsMouseLocked();
    const world::EntityId Camera = UpdateActiveCamera();
    const bool FreeCameraLooking = Self->FreeCameraEnabled &&
        Self->ActiveWorld.Has<world::FreeFlyCameraComponent>(Camera) &&
        platform::InputActionMap::IsContextActionDown(
                                       Self->ActiveWorld.GetTuning<platform::InputBindingsParams>(),
                                       platform::FreeCameraInputContext,
                                       "fly_look"_id,
                                       Input
        );
    Self->Latch.Accumulate(Input, !InputSuppressed && (Input.Injected || MouseLocked));

    if (FreeCameraLooking) {
        Self->AccumulatedLookDelta += Input.LookDelta;
        Self->RightMouseLooking = true;
    } else {
        Self->AccumulatedLookDelta = core::Vec2{0.0f, 0.0f};
        Self->RightMouseLooking = false;
    }

    if (!Clock.Deterministic && Self->FreeCameraEnabled && !InputSuppressed) {
        platform::InputFrame CameraInput = Input;
        if (!Self->RightMouseLooking) {
            CameraInput.LookDelta = core::Vec2{0.0f, 0.0f};
        }
        Self->AccumulatedLookDelta = core::Vec2{0.0f, 0.0f};
        ApplyFreeCameraInput(CameraInput, std::clamp(Clock.FrameDeltaSec, 0.0, 0.1));
    }
}

u32 Runtime::GetTicksThisFrame(u32 ClockTicks) const noexcept {
    if (Self->SimulationPaused && Self->PendingSimulationSteps > 0) {
        return 1;  // one requested step a frame, whatever the clock says: a frame of input reaches exactly one tick
    }
    if (!Self->Replay.IsRunning()) {
        return ClockTicks;
    }
    return Self->SimulationPaused ? 0u : GetReplayTicksThisFrame(ClockTicks);
}

core::Result<Runtime::FixedTicksResult> Runtime::RunFixedTicks(
    FrameContext& Context,
    const FrameClock& Clock,
    StageTimes& Stages
) {
    const bool Replaying = Self->Replay.IsRunning();
    const TickPace Pace{
        .FastForward = Clock.Deterministic ? 1.0
            : Replaying                    ? Self->PlaySpeed
                                           : std::max(1.0, Self->PlaySpeed),
        .SlowMotion = std::min(1.0, Self->PlaySpeed),
        .Replaying = Replaying,
    };
    const core::FixedStepResult StepResult = Self->Stepper.Advance(Clock.FrameDeltaSec * Pace.FastForward);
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
    }
    Self->Stats.LastFrameTicks = TicksRun;
    Self->Stats.MaxFrameTicks = std::max(Self->Stats.MaxFrameTicks, TicksRun);

    FinishReplayIfDone();

    return FixedTicksResult{
        .InterpolationAlpha = Replaying ? 1.0 : ComputeInterpolationAlpha(StepResult.Alpha, Clock.Deterministic),
        .GameDeltaSec = CatchingUp      ? LastTickSec
            : Replaying || IsTimeHeld() ? TickGameTimeSec
                                        : Clock.FrameDeltaSec * Pace.FastForward * Pace.SlowMotion,
    };
}

void Runtime::PrepareFirstTick(bool Starts) {
    const u64 EditCount = Self->SceneEdits.GetRecordCount();
    auto& Navigation = *Self->ActiveWorld.TryGetResource<navigation::NavigationState>();
    if (!Navigation.IsBuilt()) {
        Self->NavigationEditCount = EditCount;
    }
    if (!Starts) {
        return;
    }
    // A scene made empty has no player until it is played.
    JoinPlayer(Self->ActiveWorld, 0);
    if (Self->NavigationEditCount != EditCount) {
        Navigation.Reset();
    }
}

// A replay that catches up draws one frame for many ticks. What moves per frame (particles) still takes every tick.
core::Result<void> Runtime::RunUndrawnFrameUpdate(u64 FrameIndex, f64 TickSec) {
    Self->ActiveWorld.SetResource(
        world::FrameTime{
            .Frame = FrameIndex,
            .DeltaSec = TickSec,
            .GameDeltaSec = TickSec,
            .LatestTick = Self->Stats.SimTicksExecuted,
            .SceneStarted = Self->SceneStarted,
        }
    );
    world::SystemContext SystemContext{.TargetWorld = &Self->ActiveWorld};
    return RunSystemStage(world::SystemStage::FrameUpdate, SystemContext);
}

core::Result<f64> Runtime::RunFixedTick(
    FrameContext& Context,
    const FrameClock& Clock,
    const TickPace& Pace,
    u32 TickOffset,
    StageTimes& Stages
) {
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
    Self->SceneAwaitsTick = false;
    Context.SimTick = Self->Stats.SimTicksExecuted;
    Context.Input.Tick = Context.SimTick;
    Context.Input.DeltaSec = static_cast<f32>(Self->Config.GetFixedTimestepSec());

    Stages.Restart();
    gameplay::PlayerInputs TickInputs = ResolveTickInput(Context.Input, Clock, Pace, TickOffset, Time);

#if !defined(NDEBUG) || defined(PLANA_ENABLE_ASSERTS)
    if (const std::string RuleErrors = Self->ActiveWorld.RecheckComponentRules(); !RuleErrors.empty()) {
        PLANA_ASSERT(false, "entities break component rules:\n{}", RuleErrors);
    }
#endif
    PublishTickResources(Context.SimTick, Clock, Pace, Time, std::move(TickInputs));
    if (core::Result<void> Ran = RunFixedTickStages(Stages); !Ran) {
        return core::Fail(std::move(Ran).error());
    }
    FinishPreviewSeek();
    TakeTickEndRequests();
    DropUntakenRequests(Context.SimTick);
    ApplyPendingSaveGame();
    WritePlayerSettingsIfChanged();
    ApplyPendingSceneLoad();
    AnswerSaveSlotRequests();
    ApplyPendingUiScreens();

    Context.Input.ClearKeyTransitions();
    ++Self->Stats.SimTicksExecuted;
    CaptureKeyframeIfDue();
    return Time.DeltaSec;
}

gameplay::PlayerInputs Runtime::EvaluatePlayerInputs(const platform::InputFrame& Input, core::Vec2 RigLookDelta) {
    const auto& Bindings = Self->ActiveWorld.GetTuning<platform::InputBindingsParams>();
    const u64 Revision = Self->ActiveWorld.GetTuningRevision<platform::InputBindingsParams>();
    gameplay::PlayerInputs Inputs;
    for (u32 Slot = 0; Slot < Self->LocalPlayers; ++Slot) {
        platform::InputFrame Own = Self->LocalPlayers > 1u ? Input.ForLocalPlayer(Slot) : Input;
        Own.LookDelta = Slot == 0u ? RigLookDelta : core::Vec2{0.0f, 0.0f};
        Inputs.Slots[Slot] = Self->InputActions[Slot].Evaluate(
            Bindings,
            Revision,
            gameplay::InputContextOf(Self->ActiveWorld, Slot),
            Own,
            Slot == 0u ? Self->Pointer : std::nullopt
        );
        InputTickLog::ClearNegativeZeros(Inputs.Slots[Slot]);
    }
    return Inputs;
}

gameplay::PlayerInputs Runtime::ResolveTickInput(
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

    UpdateActiveCamera();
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

    gameplay::PlayerInputs TickInputs = EvaluatePlayerInputs(Input, TickRigLookDelta);
    if (Pace.Replaying) {
        InOutTime.ReplayCatchingUp = IsReplayCatchingUp();
        ReadReplayTick(TickInputs, InOutTime.DeltaSec);
        InOutTime.Speed = InOutTime.DeltaSec / Self->Config.GetFixedTimestepSec();
    }
    if (!Self->SceneStarted) {
        PrepareFirstTick(InOutTime.DeltaSec > 0.0);
    }
    RecordTickInput(TickInputs, InOutTime.DeltaSec);
    if (IsGamePaused() && InOutTime.DeltaSec > 0.0) {
        InOutTime.DeltaSec = 0.0;
        InOutTime.PausedByGame = true;
    }
    Self->SceneStarted = Self->SceneStarted || InOutTime.DeltaSec > 0.0 || InOutTime.PausedByGame;
    return TickInputs;
}

void Runtime::PublishTickResources(
    u64 Tick,
    const FrameClock& Clock,
    const TickPace& Pace,
    const TickTime& Time,
    gameplay::PlayerInputs&& TickInputs
) {
    Self->ActiveWorld.ClearMessages();
    for (u32 Slot = 0; Slot < gameplay::MaxPlayerSlots; ++Slot) {
        if (std::optional<platform::ResolvedInputActions> Submitted =
                std::exchange(Self->SubmittedPlayerInputs[Slot], std::nullopt)) {
            TickInputs.Slots[Slot] = *std::move(Submitted);
        }
    }
    if (Self->Sequences.LocksPlayerInput(Self->ActiveWorld)) {
        TickInputs = gameplay::PlayerInputs{};
    }
    Self->ActiveWorld.SetResource(std::move(TickInputs));
    const f64 StepSec = Self->Config.GetFixedTimestepSec();
    StopPreviewAtEnd(StepSec * Pace.SlowMotion);
    const bool PreviewPlays = Self->Preview.has_value() && Self->Preview->Playing;
    const f64 Speed = PreviewPlays ? Pace.SlowMotion : Time.Speed;
    Self->ActiveWorld.SetResource(
        world::FixedTime{
            .Tick = Tick,
            .StepSec = StepSec,
            .DeltaSec = static_cast<f32>(PreviewPlays ? StepSec * Speed : Time.DeltaSec),
            .Speed = Speed,
            .RealTime =
                std::abs(Speed - 1.0) < 1.0e-6 && std::abs(Pace.FastForward - 1.0) < 1.0e-6 && !Time.ReplayCatchingUp,
            .Deterministic = Clock.Deterministic,
            .PausedByGame = Time.PausedByGame,
            .PreviewsSequence = PreviewPlays,
        }
    );
}

core::Result<void> Runtime::RerunAnimationStage(bool WaitForAssets) {
    const world::FixedTime LatestTick = *std::as_const(Self->ActiveWorld).TryGetResource<world::FixedTime>();
    world::FixedTime Still = LatestTick;
    Still.DeltaSec = 0.0f;
    Still.Speed = 0.0;
    Still.RealTime = false;
    Still.Deterministic = WaitForAssets;
    Self->ActiveWorld.SetResource(Still);
    world::SystemContext Context{.TargetWorld = &Self->ActiveWorld};
    core::Result<void> Ran = RunSystemStage(world::SystemStage::Animation, Context);
    Self->ActiveWorld.SetResource(LatestTick);
    return Ran;
}

core::Result<void> Runtime::RunFixedTickStages(StageTimes& Stages) {
    world::SystemContext SystemContext{.TargetWorld = &Self->ActiveWorld};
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

core::Result<void> Runtime::RunSystemStage(world::SystemStage Stage, world::SystemContext& Context) {
    core::Result<void> Ran = Self->Systems.RunStage(Stage, Context);
    if (!Ran) {
        return core::Fail(
            std::move(Ran).error().WithContext(std::format("stage {} did not run", core::EnumName(Stage)))
        );
    }
    return {};
}

void Runtime::DropUntakenRequests(u64 Tick) {
    if (std::as_const(Self->ActiveWorld).TryGetResource<world::FixedTime>()->IsPaused()) {
        return;
    }
    for (const world::World::UntakenRequests& Untaken : Self->ActiveWorld.EndRequestTick()) {
        if (Self->ReportedUntakenRequests.insert(Untaken.TypeName).second) {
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

void Runtime::SetRenderInterpolation(FrameContext& Context, const FrameClock& Clock, const FixedTicksResult& Ticks) {
    Self->ActiveWorld.SetResource(
        world::FrameTime{
            .Frame = Context.FrameIndex,
            .DeltaSec = Clock.FrameDeltaSec,
            .GameDeltaSec = Ticks.GameDeltaSec,
            .InterpolationAlpha = Ticks.InterpolationAlpha,
            .LatestTick = Self->Stats.SimTicksExecuted,
            .SceneStarted = Self->SceneStarted,
        }
    );
    UpdateDrawnCameraInput(Context.Input, Ticks.InterpolationAlpha);
    Context.SimTick = Self->Stats.SimTicksExecuted;
    Context.InterpolationAlpha = Ticks.InterpolationAlpha;
}

void Runtime::UpdateDrawnCameraInput(const platform::InputFrame& Input, f64 InterpolationAlpha) {
    gameplay::DrawnCameraInput Drawn{.FreeFlyMovesPerFrame = FreeFlyMovesPerFrame()};
    if (InterpolationAlpha < 1.0 && !Self->Sequences.LocksPlayerInput(Self->ActiveWorld)) {
        platform::InputFrame LookInput = Input;
        LookInput.LookDelta = Self->Latch.RigLookDelta;
        LookInput.DeltaSec = static_cast<f32>(Self->Config.GetFixedTimestepSec() * InterpolationAlpha);
        LookInput.HasGamepadAnalog = LookInput.HasGamepadAnalog && LookInput.DeltaSec > 0.0f;
        Drawn.PendingLook = platform::InputActionMap::ResolveLookDelta(
            Self->ActiveWorld.GetTuning<platform::InputBindingsParams>(),
            GetInputContext(),
            LookInput
        );
    }
    Self->ActiveWorld.SetResource(Drawn);
}

bool Runtime::FreeFlyMovesPerFrame() const noexcept {
    return Self->FreeCameraEnabled && !Self->ExtractConfig.DeterministicClock;
}

void Runtime::RecordFrameImage() {
    render::ImageRgba8 Image;
    if (IsGraphicsActive() && Self->FrameRecording.has_value() && Self->RendererLayer->ReadLastFrameImage(Image)) {
        // A copy, because the hook may stop the recording that holds it.
        const FrameImageHook OnImage = Self->FrameRecording->OnImage;
        OnImage(Image);
    }
}

core::Result<void> Runtime::RunFrameStages(const FrameContext& Context, StageTimes& Stages) {
    if (Self->SceneAwaitsTick) {
        RunFrameHooks(FrameHookPoint::BeforeRender, Context);
        RecordFrameImage();
        return {};
    }
    Stages.Restart();
    {
        PLANA_PROFILE_SCOPE("Stage::FrameUpdate");
        world::SystemContext FrameSystemContext{.TargetWorld = &Self->ActiveWorld};
        if (core::Result<void> Ran = RunSystemStage(world::SystemStage::FrameUpdate, FrameSystemContext); !Ran) {
            return Ran;
        }
    }
    Stages.Lap(world::SystemStage::FrameUpdate);
    {
        PLANA_PROFILE_SCOPE("Stage::Extract");
        world::SystemContext ExtractSystemContext{.TargetWorld = &Self->ActiveWorld};
        if (core::Result<void> Ran = RunSystemStage(world::SystemStage::Extract, ExtractSystemContext); !Ran) {
            return Ran;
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
            core::Result<render::FrameDraw> Frame =
                Self->RendererLayer->RenderFrame(Self->FrameRecording.has_value(), render::CaptureSource::Viewport);
            if (!Frame) {
                return core::Fail(std::move(Frame).error().WithContext("the frame was not drawn"));
            }
            if (*Frame == render::FrameDraw::Drawn) {
                RecordFrameImage();
            }
            std::vector<particles::ParticleLiveCount> Counts;
            for (const render::RenderParticleLiveCount& Count : Self->RendererLayer->GetParticleLiveCounts()) {
                Counts.push_back(particles::ParticleLiveCount{.RenderKey = Count.Key, .LiveParticles = Count.Live});
            }
            if (auto* const Instances = Self->ActiveWorld.TryGetResource<particles::ParticleInstances>()) {
                particles::ParticleSimulation::SetLiveParticleCounts(*Instances, Counts);
            }
            if (ReleaseUnusedAssets) {
                Cache.ReleaseUnused(CollectWorldAssetPaths(Self->ActiveWorld));
            }
        }
        if (ReleaseUnusedAssets) {
            Self->Assets.CollectUnreferenced();
        }
    }
    Stages.Lap(world::SystemStage::Render);
    return {};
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
    if (Clock.Timed) {
        Self->Frames.Add(MakeFrameSample(FrameWallMs, Stages));
    }
    Self->Systems.EndTimingFrame();
    PLANA_PROFILE_PLOT("FrameWallMs", FrameWallMs);
}

FrameSample Runtime::MakeFrameSample(f64 FrameWallMs, const StageTimes& Stages) const {
    FrameSample Sample{
        .FrameIndex = Self->Stats.FramesExecuted,
        .WallMs = FrameWallMs,
        .Ticks = Self->Stats.LastFrameTicks,
        .StageMs = Stages.Ms,
    };
    Self->Systems.ForEachSystemTiming([&Sample](const world::SystemDescription&, const world::SystemTiming& Timing) {
        Sample.AddSystemTime(Timing.Name, Timing.FrameMs);
    });
    return Sample;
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
            "Simulation fell behind: a frame owed more than {} fixed ticks, so {:.1f} ms of game time was dropped and "
            "the game plays slower than real time while this lasts (logged once; perf_inspect ticks)",
            Self->Config.MaxTicksPerFrame,
            DroppedSec * 1000.0
        );
    }
    Self->Stats.DroppedSimTimeSec += DroppedSec;
    ++Self->Stats.FramesWithDroppedSimTime;
}

f64 Runtime::ComputeInterpolationAlpha(f64 StepperAlpha, bool DeterministicClock) const noexcept {
    if (IsTimeHeld() && !(Self->Preview.has_value() && Self->Preview->Playing)) {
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
