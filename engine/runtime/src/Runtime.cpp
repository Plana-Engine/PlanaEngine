#include "plana/runtime/Runtime.h"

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
#include "plana/world/SceneSerializer.h"

namespace plana::runtime {

const char* FrameStageToString(FrameStage Stage) noexcept {
    switch (Stage) {
        case FrameStage::Input:
            return "Input";
        case FrameStage::PrePhysics:
            return "PrePhysics";
        case FrameStage::Physics:
            return "Physics";
        case FrameStage::TransformSync:
            return "TransformSync";
        case FrameStage::PostPhysics:
            return "PostPhysics";
        case FrameStage::Anim:
            return "Anim";
        case FrameStage::RenderSync:
            return "RenderSync";
        case FrameStage::Render:
            return "Render";
        case FrameStage::Count:
        default:
            return "Unknown";
    }
}

Runtime::Runtime() {
    physics::PhysicsWorld::RegisterComponents(ActiveWorld);
    anim::AnimationSystem::RegisterComponents(ActiveWorld);
    CameraRigSystem::RegisterComponents(ActiveWorld);
    Physics.BindWorldLifecycle(ActiveWorld);
    Anim.BindWorldLifecycle(ActiveWorld);
}

gameplay::GameModuleContext Runtime::MakeGameContext() noexcept {
    return gameplay::GameModuleContext{
        .ActiveWorld = &ActiveWorld,
        .Physics = &Physics,
        .InputActions = &InputActions,
        .Vfs = &Vfs,
        .TuningRegistry = &TuningRegistry,
    };
}

Runtime::~Runtime() {
    try {
        Shutdown();
    } catch (...) {
        std::fputs("[ERROR][Runtime] Exception during destructor Shutdown\n", stderr);
    }
}

bool Runtime::Initialize(const RuntimeConfig& InConfig) {
    if (Initialized) {
        return true;
    }

    if (InConfig.FixedTimestepSeconds <= 0.0) {
        PLANA_LOG_ERROR("Runtime", "Invalid FixedTimestepSeconds: {}", InConfig.FixedTimestepSeconds);
        return false;
    }

    Config = InConfig;
    Stats = RuntimeStats{};
    for (auto& CallbackList : StageCallbacks) {
        CallbackList.clear();
    }
    BoundaryHooks.clear();
    InBoundaryHook = false;
    FreeCameraEnabled = true;
    SimulationInputSuppressed = false;
    SceneGameModuleMismatch = false;
    WatchedSceneLogicalPath.clear();
    WatchedTuningLogicalPath.clear();
    WatchedManifestLogicalPath.clear();
    LastLoadedSceneText.clear();

    const usize ArenaBytes = std::max<usize>(Config.FrameArenaBytes, 4096);
    FrameAllocator = std::make_unique<core::LinearAllocator>(ArenaBytes);

    platform::VfsConfig VfsCfg{};
    VfsCfg.CustomContentRoot = Config.ContentRootDir;
    VfsCfg.CaptureDir = Config.CaptureDir;
    VfsCfg.AllowPhysicalPathFallback = Config.AllowPhysicalPaths;
    // Every failure below unwinds through this one rollback, which tears down exactly the stages
    // that came up (in reverse order), so a failed Initialize leaves the Runtime re-initializable.
    InitRollback Rollback{};
    const auto AbortInitialize = [this, &Rollback]() {
        RollBackInitialize(Rollback);
        return false;
    };

    if (!Vfs.Initialize(VfsCfg)) {
        return AbortInitialize();
    }
    Rollback.VfsUp = true;
    Watcher.Clear();

    Jobs.Initialize(Config.WorkerThreads);
    Rollback.JobsUp = true;
    if (!Assets.Initialize(Vfs, Jobs, Config.AssetManifestPath)) {
        return AbortInitialize();
    }
    Rollback.AssetsUp = true;
    if (Config.EnableHotReload && !Config.AssetManifestPath.empty()) {
        const std::string ManifestPhys = Vfs.ResolveReadPath(Config.AssetManifestPath);
        if (!ManifestPhys.empty()) {
            WatchedManifestLogicalPath = Config.AssetManifestPath;
            (void)Watcher.WatchFile(WatchedManifestLogicalPath, ManifestPhys);
        }
    }

    ActiveWorld.Clear();
    ActiveWorld.SetDeterministicSeed(Config.RandomSeed);

    if (!Physics.Initialize(Jobs, &Assets)) {
        return AbortInitialize();
    }
    Rollback.PhysicsUp = true;
    Anim.ResetState();
    Anim.GetGraphStore() = anim::AnimGraphStore{};
    Anim.GetSpringBoneTuning().ResetDefaults();
    Physics.GetRagdollTuning().ResetDefaults();
    InputActions.ResetDefaults();
    CameraRig.GetTuning().ResetDefaults();
    ToonLook.ResetDefaults();
    PostProcessLook.ResetDefaults();
    RegisterCoreTuningDomains();

    auto LoadRegisteredDomainsFrom = [&](usize StartIdx) {
        const auto Entries = TuningRegistry.GetEntries();
        for (usize Idx = StartIdx; Idx < Entries.size(); ++Idx) {
            const world::TuningDomainEntry& Entry = Entries[Idx];
            if (Entry.Name == "engine" || Entry.ConfigPath.empty() || !Entry.LoadFromFileFn) {
                continue;
            }
            if (!Vfs.Exists(Entry.ConfigPath)) {
                continue;
            }
            std::string Err;
            if (!Entry.LoadFromFileFn(Vfs, Entry.ConfigPath, Err)) {
                PLANA_LOG_WARN("Runtime", "Optional config '{}' failed validation: {}", Entry.ConfigPath, Err);
                continue;
            }
            if (Config.EnableHotReload) {
                const std::string PhysPath = Vfs.ResolveReadPath(Entry.ConfigPath);
                if (!PhysPath.empty()) {
                    (void)Watcher.WatchFile(Entry.ConfigPath, PhysPath);
                }
            }
        }
    };

    // Load core engine tuning configs BEFORE GameModule::OnInitialize so game modules can safely
    // layer custom input contexts, profiles, or overrides without being clobbered.
    const usize CoreDomainCount = TuningRegistry.GetEntries().size();
    LoadRegisteredDomainsFrom(0u);

    if (Config.GameModule != nullptr) {
        Config.GameModule->OnRegisterComponents(ActiveWorld);
        gameplay::GameModuleContext GameCtx = MakeGameContext();
        if (!Config.GameModule->OnInitialize(GameCtx)) {
            PLANA_LOG_ERROR("Runtime", "GameModule '{}' failed OnInitialize", Config.GameModule->GetName());
            return AbortInitialize();
        }
        Rollback.GameModuleUp = true;
    }

    // Load any game-module tuning domains registered during GameModule::OnInitialize.
    LoadRegisteredDomainsFrom(CoreDomainCount);

    if (!RegisterEngineSystems()) {
        return AbortInitialize();
    }

    const bool WantWindowGraphics = (Config.Mode == RuntimeMode::Window) && (Config.Graphics != GraphicsMode::Disabled);
    const bool WantHeadlessGraphics =
        (Config.Mode == RuntimeMode::Headless) && (Config.Graphics == GraphicsMode::Enabled);
    const bool AttemptGraphics = WantWindowGraphics || WantHeadlessGraphics;
    const bool RequireGraphics = (Config.Graphics == GraphicsMode::Enabled);

    platform::PlatformConfig PlatformCfg{};
    PlatformCfg.Mode =
        (Config.Mode == RuntimeMode::Headless) ? platform::PlatformMode::Headless : platform::PlatformMode::Window;
    PlatformCfg.Window = Config.Window;
    if (WantWindowGraphics) {
        PlatformCfg.Window.VulkanSurface = true;
    }

    if (!PlatformLayer.Initialize(PlatformCfg)) {
        return AbortInitialize();
    }
    Rollback.PlatformUp = true;

    if (AttemptGraphics) {
        auto CandidateRenderer = std::make_unique<render::Renderer>();
        render::RendererConfig RenderCfg{};
        RenderCfg.Width = PlatformLayer.GetWindowWidth();
        RenderCfg.Height = PlatformLayer.GetWindowHeight();
        RenderCfg.EnableValidation = Config.EnableGpuValidation;
        RenderCfg.EnableSwapchain = (Config.Mode == RuntimeMode::Window);
        RenderCfg.EnableVSync = Config.EnableVSync;
        RenderCfg.DemoScene = Config.DemoScene;
        RenderCfg.TargetPlatform = &PlatformLayer;
        RenderCfg.Assets = &Assets;

        if (CandidateRenderer->Initialize(RenderCfg)) {
            RendererLayer = std::move(CandidateRenderer);
        } else if (RequireGraphics) {
            PLANA_LOG_ERROR("Runtime", "Required Vulkan 1.3 Renderer failed to initialize");
            return AbortInitialize();
        } else {
            PLANA_LOG_WARN("Runtime", "Vulkan 1.3 Renderer unavailable; continuing without GPU rendering");
        }
    }

    Stepper = core::FixedTimestepStepper(Config.FixedTimestepSeconds);
    Stepper.Reset();
    WallTimer.Reset();
    FrameTimer.Reset();
    HotReloadPollTimer.Reset();
    AccumulatedLookDelta = core::Vec2{0.0f, 0.0f};
    Latch.Reset();
    RightMouseLooking = false;

    Initialized = true;

    // Load optional declarative tuning config (or default config/engine_tuning.json if present).
    if (!Config.TuningConfigPath.empty()) {
        std::string TuningErr;
        if (!LoadTuning(Config.TuningConfigPath, TuningErr)) {
            PLANA_LOG_ERROR("Runtime", "Failed to load tuning config '{}': {}", Config.TuningConfigPath, TuningErr);
            Shutdown();
            return false;
        }
    } else if (Vfs.Exists("config/engine_tuning.json")) {
        std::string IgnoredErr;
        (void)LoadTuning("config/engine_tuning.json", IgnoredErr);
    }

    // Load optional initial .scene.json if provided.
    if (!Config.InitialScenePath.empty()) {
        std::string SceneErr;
        if (!LoadScene(Config.InitialScenePath, SceneErr)) {
            PLANA_LOG_ERROR("Runtime", "Failed to load initial scene '{}': {}", Config.InitialScenePath, SceneErr);
            Shutdown();
            return false;
        }
    }

    // Reset frame delta timer AFTER asset/shader/scene initialization so Frame 0 doesn't burst
    // multiple fixed ticks in Window mode.
    FrameTimer.Reset();

    PLANA_LOG_INFO(
        "Runtime",
        "Initialized Runtime '{}' (mode={}, graphics={}, workers={}, dt={:.4f}s, seed=0x{:X})",
        Config.InstanceName,
        Config.Mode == RuntimeMode::Headless ? "Headless" : "Window",
        IsGraphicsActive(),
        Jobs.GetWorkerCount(),
        Config.FixedTimestepSeconds,
        Config.RandomSeed
    );
    return true;
}

void Runtime::RollBackInitialize(const InitRollback& Rollback) {
    // Mirrors Shutdown(): the game module goes first while every engine subsystem is still alive.
    if (Rollback.GameModuleUp && Config.GameModule != nullptr) {
        gameplay::GameModuleContext GameCtx = MakeGameContext();
        Config.GameModule->OnShutdown(GameCtx);
    }
    TuningRegistry.Clear();
    (void)Systems.RemoveSystemsWithPrefix("");
    (void)ActiveWorld.RemoveResource<gameplay::GameModuleContext>();
    (void)ActiveWorld.RemoveResource<gameplay::GameStepInfo>();

    if (Rollback.AssetsUp) {
        Assets.Shutdown();
    }
    Anim.ResetState();
    if (Rollback.PhysicsUp) {
        Physics.Shutdown();
    }
    if (Rollback.JobsUp) {
        Jobs.Shutdown();
    }
    ActiveWorld.Clear();
    Watcher.Clear();
    if (Rollback.VfsUp) {
        Vfs.Shutdown();
    }
    if (Rollback.PlatformUp) {
        PlatformLayer.Shutdown();
    }
    FrameAllocator.reset();
}

void Runtime::Shutdown() {
    if (!Initialized) {
        return;
    }

    if (Config.GameModule != nullptr) {
        gameplay::GameModuleContext GameCtx = MakeGameContext();
        Config.GameModule->OnShutdown(GameCtx);
    }
    TuningRegistry.Clear();

    Assets.Shutdown();
    if (RendererLayer) {
        RendererLayer->Shutdown();
        RendererLayer.reset();
    }
    (void)Systems.RemoveSystemsWithPrefix("");
    (void)ActiveWorld.RemoveResource<gameplay::GameModuleContext>();
    (void)ActiveWorld.RemoveResource<gameplay::GameStepInfo>();
    Anim.ResetState();
    Physics.Shutdown();
    Jobs.Shutdown();
    ActiveWorld.Clear();
    Watcher.Clear();
    Vfs.Shutdown();
    PlatformLayer.Shutdown();
    if (FrameAllocator) {
        Stats.PeakFrameArenaBytes = std::max(Stats.PeakFrameArenaBytes, FrameAllocator->GetPeakBytes());
        FrameAllocator.reset();
    }
    for (auto& CallbackList : StageCallbacks) {
        CallbackList.clear();
    }
    BoundaryHooks.clear();
    PrevObjectTransforms.clear();
    PrevEntityBonePalettes.clear();
    PrevEntityMorphWeights.clear();
    Latch.Reset();
    SimulationPaused = false;
    InBoundaryHook = false;
    InRenderSync = false;

    Initialized = false;
    PLANA_LOG_INFO(
        "Runtime",
        "Shutdown complete ({} frames, {} sim ticks)",
        Stats.FramesExecuted,
        Stats.SimTicksExecuted
    );
}

bool Runtime::IsGraphicsActive() const noexcept {
    return RendererLayer != nullptr && RendererLayer->IsInitialized();
}

u64 Runtime::RegisterStageCallback(FrameStage Stage, StageCallback Callback) {
    const auto StageIndex = static_cast<usize>(Stage);
    PLANA_ASSERT(StageIndex < StageCallbacks.size(), "Invalid FrameStage index");
    if (StageIndex >= StageCallbacks.size() || !Callback) {
        return 0ULL;
    }
    const u64 Id = NextCallbackId++;
    StageCallbacks[StageIndex].push_back(
        StageCallbackEntry{
            .Id = Id,
            .Callback = std::move(Callback),
        }
    );
    return Id;
}

void Runtime::UnregisterStageCallback(FrameStage Stage, u64 CallbackId) {
    const auto StageIndex = static_cast<usize>(Stage);
    if (CallbackId == 0ULL || StageIndex >= StageCallbacks.size()) {
        return;
    }
    std::erase_if(StageCallbacks[StageIndex], [CallbackId](const StageCallbackEntry& Item) {
        return Item.Id == CallbackId;
    });
}

u64 Runtime::RegisterFrameBoundaryHook(FrameBoundaryHook Hook) {
    if (!Hook) {
        return 0ULL;
    }
    const u64 Id = NextCallbackId++;
    BoundaryHooks.push_back(
        BoundaryHookEntry{
            .Id = Id,
            .Hook = std::move(Hook),
        }
    );
    return Id;
}

void Runtime::UnregisterFrameBoundaryHook(u64 HookId) {
    if (HookId == 0ULL) {
        return;
    }
    std::erase_if(BoundaryHooks, [HookId](const BoundaryHookEntry& Item) {
        return Item.Id == HookId;
    });
}

void Runtime::SetSceneMode(render::DemoSceneKind Kind) noexcept {
    Config.DemoScene = Kind;
    if (RendererLayer != nullptr) {
        RendererLayer->SetDemoScene(Kind);
    }
}

bool Runtime::RenderAndCaptureOffscreen(render::ImageRgba8& OutImage, bool WaitForAssets) {
    if (!IsGraphicsActive()) {
        return false;
    }

    if (Config.DemoScene == render::DemoSceneKind::WorldScene) {
        Anim.Step(ActiveWorld, Assets, Jobs, 0.0f, WaitForAssets);
        render::RenderScene Scene = BuildWorldRenderScene(false, WaitForAssets);
        if (WaitForAssets) {
            Scene.PostProcess.ForceInstantExposure = true;
        }
        RendererLayer->SetRenderScene(std::move(Scene));
    } else {
        RendererLayer->SyncDemoScene(Stats.FramesExecuted, Stats.SimTicksExecuted, Config.FixedTimestepSeconds);
    }
    if (!InRenderSync) {
        const FrameContext CaptureCtx{
            .FrameIndex = Stats.FramesExecuted,
            .SimTick = Stats.SimTicksExecuted,
            .FixedDeltaSeconds = Config.FixedTimestepSeconds,
            .FrameDeltaSeconds = Config.FixedTimestepSeconds,
            .InterpolationAlpha = 1.0,
            .RandomSeed = Config.RandomSeed,
        };
        InvokeStage(FrameStage::RenderSync, CaptureCtx);
    }
    if (!RendererLayer->RenderFrame(true)) {
        return false;
    }
    return RendererLayer->CaptureOffscreenImage(OutImage);
}

bool Runtime::StepFrame() {
    PLANA_PROFILE_SCOPE("Runtime::StepFrame");
    if (!Initialized || PlatformLayer.ShouldQuit()) {
        return false;
    }

    if (!InBoundaryHook && !BoundaryHooks.empty()) {
        struct ScopedBoundaryFlag {
            bool& Flag;
            ~ScopedBoundaryFlag() {
                Flag = false;
            }
        } Guard{.Flag = InBoundaryHook};
        InBoundaryHook = true;
        const std::vector<BoundaryHookEntry> HooksCopy = BoundaryHooks;
        for (const BoundaryHookEntry& Entry : HooksCopy) {
            if (Entry.Hook) {
                Entry.Hook();
            }
        }
        if (PlatformLayer.ShouldQuit()) {
            return false;
        }
    }

    core::Timer StepWallTimer;
    FrameAllocator->Reset();

    const f64 MeasuredDt = FrameTimer.LapSeconds();
    const bool UseDeterministicDt = Config.DeterministicClock && (Config.Mode == RuntimeMode::Headless);
    const f64 FrameDt = UseDeterministicDt ? Config.FixedTimestepSeconds : MeasuredDt;

    const u64 CurrentFrame = Stats.FramesExecuted;
    std::array<f64, static_cast<usize>(FrameStage::Count)> CurrentStageMs{};

    // 1. Input & Live Hot-Reload stage (default: poll every frame in Headless, every 100ms in Window)
    core::Timer StageTimer;
    {
        PLANA_PROFILE_SCOPE("Stage::Input");
        const u32 PollIntervalMs =
            Config.HotReloadPollIntervalMs.value_or((Config.Mode == RuntimeMode::Headless) ? 0u : 100u);
        if (PollIntervalMs == 0u || HotReloadPollTimer.ElapsedMillis() >= static_cast<f64>(PollIntervalMs)) {
            HotReloadPollTimer.Reset();
            (void)PollHotReload();
        }
    }
    const platform::InputFrame Input = PlatformLayer.PollEvents(Stats.SimTicksExecuted, static_cast<f32>(FrameDt));
    if (Input.QuitRequested) {
        return false;
    }

    // Throttle CPU spin when SDL window is minimized (0x0 pixel extent).
    if (Config.Mode == RuntimeMode::Window &&
        (PlatformLayer.GetWindowWidth() == 0 || PlatformLayer.GetWindowHeight() == 0)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(8));
    }

    FrameContext Context{
        .FrameIndex = CurrentFrame,
        .SimTick = Stats.SimTicksExecuted,
        .FixedDeltaSeconds = Config.FixedTimestepSeconds,
        .FrameDeltaSeconds = FrameDt,
        .InterpolationAlpha = 0.0,
        .RandomSeed = Config.RandomSeed,
        .Input = Input,
    };

    InvokeStage(FrameStage::Input, Context);
    if (SimulationInputSuppressed) {
        Context.Input.ClearControls();
        Latch.Reset();
    }

    Latch.Accumulate(
        Context.Input,
        FreeCameraEnabled && !SimulationInputSuppressed &&
            (Config.Mode == RuntimeMode::Headless || Context.Input.IsDown(platform::InputButton::SecondaryAction))
    );

    if (FreeCameraEnabled && Context.Input.IsDown(platform::InputButton::SecondaryAction)) {
        AccumulatedLookDelta += Context.Input.LookDelta;
        RightMouseLooking = true;
    } else {
        AccumulatedLookDelta = core::Vec2{0.0f, 0.0f};
        RightMouseLooking = false;
    }

    if (!UseDeterministicDt && FreeCameraEnabled && !SimulationInputSuppressed) {
        platform::InputFrame CamInput = Context.Input;
        if (!RightMouseLooking) {
            CamInput.LookDelta = core::Vec2{0.0f, 0.0f};
        }
        AccumulatedLookDelta = core::Vec2{0.0f, 0.0f};
        ApplyFreeCameraInput(CamInput, std::clamp(FrameDt, 0.0, 0.1));
    }
    CurrentStageMs[static_cast<usize>(FrameStage::Input)] += StageTimer.LapSeconds() * 1000.0;

    // 2. Fixed-timestep simulation pipeline
    const core::FixedStepResult StepRes = Stepper.Advance(FrameDt);
    const f64 SimSpeed = SimulationPaused ? 0.0 : Tuning.GetEngineParams().SimulationSpeedScale;
    const f64 EffectiveSimDt = std::max(0.0, Config.FixedTimestepSeconds * SimSpeed);

    for (u32 TickOffset = 0; TickOffset < StepRes.Ticks; ++TickOffset) {
        PLANA_PROFILE_SCOPE("Runtime::FixedTick");
        Context.SimTick = Stats.SimTicksExecuted;
        Context.Input.Tick = Context.SimTick;
        Context.Input.DeltaSeconds = static_cast<f32>(Config.FixedTimestepSeconds);

        core::Vec2 TickRigLookDelta{0.0f, 0.0f};
        if (TickOffset == 0) {
            TickRigLookDelta = Latch.ConsumeInto(Context.Input);
        } else {
            Context.Input.PressedMask = 0;
            Context.Input.ReleasedMask = 0;
            Context.Input.KeysPressedMask = {};
            Context.Input.KeysReleasedMask = {};
            Context.Input.ScrollDelta = 0.0f;
        }

        StageTimer.Reset();
        if (UseDeterministicDt) {
            if (TickOffset == 0 && RightMouseLooking) {
                Context.Input.LookDelta = AccumulatedLookDelta;
                AccumulatedLookDelta = core::Vec2{0.0f, 0.0f};
            } else {
                Context.Input.LookDelta = core::Vec2{0.0f, 0.0f};
            }
            if (FreeCameraEnabled) {
                ApplyFreeCameraInput(Context.Input, Config.FixedTimestepSeconds);
            }
        } else {
            Context.Input.LookDelta = core::Vec2{0.0f, 0.0f};
        }

        platform::InputFrame ActionInput = Context.Input;
        ActionInput.LookDelta = TickRigLookDelta;
        CurrentTick.Resolved = InputActions.Evaluate(ActionInput);
        if (Config.DemoScene == render::DemoSceneKind::WorldScene) {
            gameplay::GameStepInfo GameStep{};
            GameStep.FrameIndex = Context.FrameIndex;
            GameStep.SimTick = Context.SimTick;
            GameStep.FixedDeltaSeconds = Config.FixedTimestepSeconds;
            GameStep.EffectiveSimDeltaSeconds = EffectiveSimDt;
            GameStep.SimulationPaused = SimulationPaused;
            GameStep.FreeCameraEnabled = FreeCameraEnabled;
            GameStep.SimulationInputSuppressed = SimulationInputSuppressed;
            GameStep.RawInput = ActionInput;
            GameStep.ResolvedInput = &CurrentTick.Resolved;
            ActiveWorld.SetResource(GameStep);
        } else {
            (void)ActiveWorld.RemoveResource<gameplay::GameStepInfo>();
        }
        CurrentTick.EffectiveSimDt = EffectiveSimDt;
        CurrentTick.SimSpeed = SimSpeed;
        CurrentTick.UseDeterministicDt = UseDeterministicDt;

        // Engine and game systems run from the SystemScheduler (RegisterEngineSystems); stage
        // callbacks keep running after each stage's systems, followed by the deferred command flush.
        world::SystemContext SystemCtx{
            .TargetWorld = &ActiveWorld,
            .Stage = world::SystemStage::Input,
            .FrameIndex = Context.FrameIndex,
            .SimTick = Context.SimTick,
            .DeltaSeconds = EffectiveSimDt,
        };
        (void)Systems.RunStage(world::SystemStage::Input, SystemCtx);
        (void)Systems.RunStage(world::SystemStage::PrePhysics, SystemCtx);
        InvokeStage(FrameStage::PrePhysics, Context);
        CurrentStageMs[static_cast<usize>(FrameStage::PrePhysics)] += StageTimer.LapSeconds() * 1000.0;
        (void)Systems.RunStage(world::SystemStage::Physics, SystemCtx);
        InvokeStage(FrameStage::Physics, Context);
        CurrentStageMs[static_cast<usize>(FrameStage::Physics)] += StageTimer.LapSeconds() * 1000.0;
        (void)Systems.RunStage(world::SystemStage::TransformSync, SystemCtx);
        InvokeStage(FrameStage::TransformSync, Context);
        CurrentStageMs[static_cast<usize>(FrameStage::TransformSync)] += StageTimer.LapSeconds() * 1000.0;
        (void)Systems.RunStage(world::SystemStage::PostPhysics, SystemCtx);
        InvokeStage(FrameStage::PostPhysics, Context);
        ActiveWorld.FlushCommands();
        CurrentStageMs[static_cast<usize>(FrameStage::PostPhysics)] += StageTimer.LapSeconds() * 1000.0;
        (void)Systems.RunStage(world::SystemStage::Anim, SystemCtx);
        InvokeStage(FrameStage::Anim, Context);
        CurrentStageMs[static_cast<usize>(FrameStage::Anim)] += StageTimer.LapSeconds() * 1000.0;

        Context.Input.PressedMask = 0;
        Context.Input.ReleasedMask = 0;
        ++Stats.SimTicksExecuted;
    }

    if (StepRes.Ticks == 0 && Config.DemoScene == render::DemoSceneKind::WorldScene) {
        Anim.Step(ActiveWorld, Assets, Jobs, 0.0f, UseDeterministicDt);
    }

    // 3. Render extraction & submission pipeline
    Context.SimTick = Stats.SimTicksExecuted;
    Context.InterpolationAlpha = StepRes.Alpha;
    StageTimer.Reset();
    {
        PLANA_PROFILE_SCOPE("Stage::RenderSync");
        world::SystemContext FrameSystemCtx{
            .TargetWorld = &ActiveWorld,
            .Stage = world::SystemStage::RenderSync,
            .FrameIndex = Context.FrameIndex,
            .SimTick = Context.SimTick,
            .DeltaSeconds = FrameDt,
        };
        (void)Systems.RunStage(world::SystemStage::RenderSync, FrameSystemCtx);
        InvokeStage(FrameStage::RenderSync, Context);
    }
    CurrentStageMs[static_cast<usize>(FrameStage::RenderSync)] += StageTimer.LapSeconds() * 1000.0;

    {
        PLANA_PROFILE_SCOPE("Stage::Render");
        InvokeStage(FrameStage::Render, Context);
        if (IsGraphicsActive()) {
            if (!RendererLayer->RenderFrame(false)) {
                PLANA_LOG_ERROR("Runtime", "Renderer::RenderFrame failed on frame {}", CurrentFrame);
                return false;
            }
        }
    }
    CurrentStageMs[static_cast<usize>(FrameStage::Render)] += StageTimer.LapSeconds() * 1000.0;

    const f64 FrameWallMs = StepWallTimer.ElapsedMillis();
    ++Stats.FramesExecuted;
    const bool IsTimedFrame = Stats.FramesExecuted > Config.TimingWarmupFrames;
    Stats.LastFrameTimeMs = FrameWallMs;
    if (IsTimedFrame) {
        ++Stats.TimedFrames;
        Stats.TotalWallTimeMs += FrameWallMs;
        Stats.MaxFrameTimeMs = std::max(Stats.MaxFrameTimeMs, FrameWallMs);
        Stats.AvgFrameTimeMs = Stats.TotalWallTimeMs / static_cast<f64>(Stats.TimedFrames);
    }
    Stats.LastFrameArenaBytes = FrameAllocator->GetUsedBytes();
    Stats.PeakFrameArenaBytes = std::max(Stats.PeakFrameArenaBytes, FrameAllocator->GetPeakBytes());

    for (usize Idx = 0; Idx < CurrentStageMs.size(); ++Idx) {
        RecordStageDuration(static_cast<FrameStage>(Idx), CurrentStageMs[Idx], IsTimedFrame);
    }

    PLANA_PROFILE_PLOT("FrameWallMs", FrameWallMs);
    PLANA_PROFILE_FRAME();
    return !PlatformLayer.ShouldQuit();
}

u64 Runtime::StepFrames(u64 FrameCount) {
    u64 Executed = 0;
    for (u64 Index = 0; Index < FrameCount; ++Index) {
        if (!StepFrame()) {
            break;
        }
        ++Executed;
    }
    return Executed;
}

RuntimeStats Runtime::Run() {
    if (!Initialized) {
        return Stats;
    }

    while (!PlatformLayer.ShouldQuit()) {
        if (Config.MaxFrames > 0 && Stats.FramesExecuted >= Config.MaxFrames) {
            break;
        }
        if (!StepFrame()) {
            break;
        }
    }

    return Stats;
}

nlohmann::json Runtime::BuildCpuStageTimingsJson() const {
    nlohmann::json CpuStagesJson = nlohmann::json::object();
    for (usize Idx = 0; Idx < Stats.StageTimings.size(); ++Idx) {
        const auto Stage = static_cast<FrameStage>(Idx);
        const StageTimingStats& Timing = Stats.StageTimings[Idx];
        CpuStagesJson[FrameStageToString(Stage)] = {
            {"last_ms", Timing.LastMs},
            {"avg_ms", Timing.AvgMs},
            {"max_ms", Timing.MaxMs},
        };
    }
    return CpuStagesJson;
}

nlohmann::json Runtime::CapturePerfSnapshot(bool ResetPeaks) {
    nlohmann::json CpuStagesJson = BuildCpuStageTimingsJson();

    nlohmann::json GpuJson{
        {"graphics_active", IsGraphicsActive()},
        {"timestamps_supported", false},
        {"frame_time_ms", 0.0},
        {"draw_calls", 0u},
        {"instances_submitted", 0u},
        {"shadow_cascades_rendered", 0u},
        {"triangles_submitted", 0u},
        {"debug_lines_submitted", 0u},
        {"overlay_draw_calls", 0u},
        {"uploaded_asset_bytes", 0u},
        {"passes", nlohmann::json::array()},
    };

    nlohmann::json ValidationJson{
        {"enabled", false},
        {"error_count", 0u},
        {"warning_count", 0u},
    };

    if (IsGraphicsActive()) {
        rhi::Device& Dev = RendererLayer->GetDevice();
        Dev.WaitIdle();

        const render::RenderFrameStats& RStats = RendererLayer->GetLastFrameStats();
        nlohmann::json PassesArray = nlohmann::json::array();
        for (const rhi::GpuPassTiming& Pass : Dev.GetLastGpuPassTimings()) {
            PassesArray.push_back({
                {"name", Pass.Name},
                {"duration_ms", Pass.DurationMs},
            });
        }

        GpuJson = {
            {"graphics_active", true},
            {"timestamps_supported", Dev.GetProperties().SupportsTimestampQueries},
            {"frame_time_ms", Dev.GetLastGpuFrameTimeMs()},
            {"draw_calls", RStats.DrawCalls},
            {"instances_submitted", RStats.InstancesSubmitted},
            {"shadow_cascades_rendered", RStats.ShadowCascadesRendered},
            {"triangles_submitted", RStats.TrianglesSubmitted},
            {"debug_lines_submitted", RStats.DebugLinesSubmitted},
            {"overlay_draw_calls", RStats.OverlayDrawCalls},
            {"uploaded_asset_bytes", RStats.UploadedAssetBytes},
            {"passes", std::move(PassesArray)},
        };

        const rhi::ValidationStats Val = Dev.GetValidationStats();
        ValidationJson = {
            {"enabled", Dev.IsValidationEnabled()},
            {"error_count", Val.ErrorCount},
            {"warning_count", Val.WarningCount},
        };
    }

    nlohmann::json Snapshot{
        {"instance_name", Config.InstanceName},
        {"frames_executed", Stats.FramesExecuted},
        {"sim_ticks_executed", Stats.SimTicksExecuted},
        {"frame_wall_time_ms",
         {
             {"last_ms", Stats.LastFrameTimeMs},
             {"avg_ms", Stats.AvgFrameTimeMs},
             {"max_ms", Stats.MaxFrameTimeMs},
             {"total_ms", Stats.TotalWallTimeMs},
             {"timed_frames", Stats.TimedFrames},
             {"warmup_frames", Config.TimingWarmupFrames},
         }},
        {"cpu_stages_ms", std::move(CpuStagesJson)},
        {"gpu", std::move(GpuJson)},
        {"memory",
         {
             {"frame_arena_last_bytes", Stats.LastFrameArenaBytes},
             {"frame_arena_peak_bytes", Stats.PeakFrameArenaBytes},
             {"frame_arena_capacity_bytes", FrameAllocator != nullptr ? FrameAllocator->GetCapacityBytes() : 0ULL},
         }},
        {"assets",
         {
             {"pending_async_jobs", Assets.GetPendingAsyncCount()},
         }},
        {"world",
         {
             {"alive_entities", ActiveWorld.GetAliveEntityCount()},
             {"debug_lines", ActiveWorld.GetDebugDraw().GetLineCount()},
             {"hot_reload_events", Stats.HotReloadEventsApplied},
         }},
        {"validation", std::move(ValidationJson)},
    };

    if (ResetPeaks) {
        Stats.MaxFrameTimeMs = Stats.LastFrameTimeMs;
        Stats.PeakFrameArenaBytes = Stats.LastFrameArenaBytes;
        for (StageTimingStats& Timing : Stats.StageTimings) {
            Timing.MaxMs = Timing.LastMs;
        }
    }

    return Snapshot;
}

nlohmann::json Runtime::Inspect() const {
    nlohmann::json Json{
        {"subsystem", "plana::runtime::Runtime"},
        {"instance_name", Config.InstanceName},
        {"initialized", Initialized},
        {"mode", Config.Mode == RuntimeMode::Headless ? "Headless" : "Window"},
        {"graphics_active", IsGraphicsActive()},
        {"fixed_timestep_seconds", Config.FixedTimestepSeconds},
        {"random_seed", Config.RandomSeed},
        {"agent_ipc_port_configured", Config.AgentIpcPort},
        {"stats",
         {
             {"frames_executed", Stats.FramesExecuted},
             {"timing_warmup_frames", Config.TimingWarmupFrames},
             {"timed_frames", Stats.TimedFrames},
             {"sim_ticks_executed", Stats.SimTicksExecuted},
             {"last_frame_time_ms", Stats.LastFrameTimeMs},
             {"total_wall_time_ms", Stats.TotalWallTimeMs},
             {"avg_frame_time_ms", Stats.AvgFrameTimeMs},
             {"max_frame_time_ms", Stats.MaxFrameTimeMs},
             {"peak_frame_arena_bytes", Stats.PeakFrameArenaBytes},
             {"hot_reload_events_applied", Stats.HotReloadEventsApplied},
             {"cpu_stages_ms", BuildCpuStageTimingsJson()},
         }},
        {"job_system", Jobs.Inspect()},
        {"platform", PlatformLayer.Inspect()},
        {"vfs", Vfs.Inspect()},
        {"file_watcher", Watcher.Inspect()},
        {"asset_manager", Assets.Inspect()},
        {"input_actions", InputActions.Inspect()},
        {"physics", Physics.Inspect()},
        {"animation", Anim.Inspect()},
        {"camera_rig", CameraRig.Inspect()},
        {"toon_look", ToonLook.Inspect()},
        {"post_process_look", PostProcessLook.Inspect()},
        {"color_lut", LookLutCache.Inspect()},
        {"tuning", Tuning.Inspect()},
        {"world", ActiveWorld.Inspect()},
        {"systems", Systems.Inspect()},
        {"game_module",
         {
             {"active", Config.GameModule != nullptr ? std::string(Config.GameModule->GetName()) : std::string{}},
             {"scene_required", ActiveWorld.GetRequiredGameModule()},
             {"scene_mismatch", SceneGameModuleMismatch},
         }},
    };

    if (RendererLayer != nullptr) {
        Json["renderer"] = RendererLayer->Inspect();
    }
    return Json;
}

void Runtime::InvokeStage(FrameStage Stage, const FrameContext& Context) {
    const auto StageIndex = static_cast<usize>(Stage);
    const bool WasInRenderSync = InRenderSync;
    if (Stage == FrameStage::RenderSync) {
        InRenderSync = true;
    }
    const std::vector<StageCallbackEntry> Copy = StageCallbacks[StageIndex];
    for (const StageCallbackEntry& Entry : Copy) {
        if (Entry.Callback) {
            Entry.Callback(Context, Jobs, *FrameAllocator);
        }
    }
    if (Stage < FrameStage::RenderSync) {
        ActiveWorld.FlushCommands();
    }
    InRenderSync = WasInRenderSync;
}

void Runtime::RecordStageDuration(FrameStage Stage, f64 DurationMs, bool IsTimedFrame) noexcept {
    const auto Idx = static_cast<usize>(Stage);
    if (Idx >= Stats.StageTimings.size()) {
        return;
    }
    StageTimingStats& Entry = Stats.StageTimings[Idx];
    Entry.LastMs = DurationMs;
    if (!IsTimedFrame) {
        return;
    }
    Entry.TotalMs += DurationMs;
    Entry.MaxMs = std::max(Entry.MaxMs, DurationMs);
    if (Stats.TimedFrames > 0) {
        Entry.AvgMs = Entry.TotalMs / static_cast<f64>(Stats.TimedFrames);
    }
}

}  // namespace plana::runtime
