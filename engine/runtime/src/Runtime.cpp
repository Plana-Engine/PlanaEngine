#include "plana/runtime/Runtime.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <format>
#include <limits>
#include <nlohmann/json.hpp>
#include <thread>
#include <utility>

#include "HumanoidRuntimeBridge.h"
#include "RuntimeImpl.h"
#include "plana/audio/AudioPacer.h"
#include "plana/core/Assert.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/gameplay/GameModule.h"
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
        case FrameStage::Animation:
            return "Animation";
        case FrameStage::RenderSync:
            return "RenderSync";
        case FrameStage::Render:
            return "Render";
        case FrameStage::Count:
        default:
            return "Unknown";
    }
}

Runtime::Runtime()
    : Self(std::make_unique<Impl>()) {
    physics::PhysicsWorld::RegisterComponents(Self->ActiveWorld);
    anim::AnimationSystem::RegisterComponents(Self->ActiveWorld);
    CameraRigSystem::RegisterComponents(Self->ActiveWorld);
    Self->Physics.BindWorldLifecycle(Self->ActiveWorld);
    Self->Animation.BindWorldLifecycle(Self->ActiveWorld);
}

gameplay::GameModuleContext Runtime::MakeGameContext() noexcept {
    return gameplay::GameModuleContext{
        .ActiveWorld = &Self->ActiveWorld,
        .Physics = gameplay::GamePhysics(Self->Physics),
        .InputContexts = gameplay::GameInputContexts(Self->InputActions),
        .Particles = gameplay::GameParticles(Self->Particles),
        .TuningRegistry = &Self->TuningRegistry,
    };
}

Runtime::~Runtime() {
    try {
        Shutdown();
    } catch (...) {
        std::fputs("[ERROR][Runtime] Exception during destructor Shutdown\n", stderr);
    }
}

bool Runtime::IsInitialized() const noexcept {
    return Self->Initialized;
}

render::DemoSceneKind Runtime::GetSceneMode() const noexcept {
    return Self->Config.DemoScene;
}

void Runtime::SetFreeCameraEnabled(bool Enabled) noexcept {
    Self->FreeCameraEnabled = Enabled;
}

bool Runtime::IsFreeCameraEnabled() const noexcept {
    return Self->FreeCameraEnabled;
}

void Runtime::UpdateMouseLock(platform::InputFrame& Input) {
    platform::Platform& PlatformRef = Self->PlatformLayer;
    if (Self->Config.Mode == RuntimeMode::Headless) {
        return;
    }
    const bool RigWantsLock = Self->Config.DemoScene == render::DemoSceneKind::WorldScene &&
        Self->CameraRig.WantsMouseLock() && !Self->SimulationInputSuppressed;
    if (PlatformRef.IsMouseLocked()) {
        if (!RigWantsLock) {
            (void)PlatformRef.SetMouseLocked(false);
        }
        return;
    }
    // FreeCameraEnabled is false while DevTools has the pointer outside the game view.
    if (!RigWantsLock || !Self->FreeCameraEnabled || !Input.WasPressed(platform::InputButton::PrimaryAction)) {
        return;
    }
    if (!PlatformRef.SetMouseLocked(true)) {
        return;
    }
    Input.PressedMask &= ~platform::ButtonBit(platform::InputButton::PrimaryAction);
    const auto MouseLeftBit = static_cast<usize>(platform::KeyCode::MouseLeft);
    Input.KeysPressedMask[MouseLeftBit / 64u] &= ~(1ULL << (MouseLeftBit % 64u));
}

void Runtime::SetSimulationInputSuppressed(bool Suppressed) noexcept {
    Self->SimulationInputSuppressed = Suppressed;
}

bool Runtime::IsSimulationInputSuppressed() const noexcept {
    return Self->SimulationInputSuppressed;
}

void Runtime::SetSimulationPaused(bool Paused) noexcept {
    Self->SimulationPaused = Paused;
    if (!Paused) {
        Self->PendingSimulationSteps = 0;
    }
}

bool Runtime::IsSimulationPaused() const noexcept {
    return Self->SimulationPaused;
}

void Runtime::SetRebuildRestartAvailable(bool Available) noexcept {
    Self->RebuildRestartAvailable = Available;
    if (!Available) {
        Self->RebuildRestartRequested = false;
    }
}

bool Runtime::IsRebuildRestartAvailable() const noexcept {
    return Self->RebuildRestartAvailable;
}

void Runtime::RequestRebuildRestart() noexcept {
    Self->RebuildRestartRequested = Self->RebuildRestartAvailable;
}

bool Runtime::TakeRebuildRestartRequest() noexcept {
    return std::exchange(Self->RebuildRestartRequested, false);
}

void Runtime::RequestSimulationStep(u32 Ticks) noexcept {
    if (!Self->SimulationPaused || Ticks == 0) {
        return;
    }
    const u32 Room = std::numeric_limits<u32>::max() - Self->PendingSimulationSteps;
    Self->PendingSimulationSteps += std::min(Ticks, Room);
}

u32 Runtime::GetPendingSimulationSteps() const noexcept {
    return Self->PendingSimulationSteps;
}

void Runtime::SetPlaySpeed(f64 Speed) noexcept {
    Self->PlaySpeed = std::isfinite(Speed) ? std::clamp(Speed, MinPlaySpeed, MaxPlaySpeed) : 1.0;
}

f64 Runtime::GetPlaySpeed() const noexcept {
    return Self->PlaySpeed;
}

const core::LogHistory& Runtime::GetLogHistory() const noexcept {
    return Self->Logs;
}

const std::string& Runtime::GetLoadedScenePath() const noexcept {
    return Self->WatchedSceneLogicalPath;
}

core::JobSystem& Runtime::GetJobSystem() noexcept {
    return Self->Jobs;
}

const core::JobSystem& Runtime::GetJobSystem() const noexcept {
    return Self->Jobs;
}

platform::Platform& Runtime::GetPlatform() noexcept {
    return Self->PlatformLayer;
}

const platform::Platform& Runtime::GetPlatform() const noexcept {
    return Self->PlatformLayer;
}

platform::VirtualFileSystem& Runtime::GetVfs() noexcept {
    return Self->Vfs;
}

const platform::VirtualFileSystem& Runtime::GetVfs() const noexcept {
    return Self->Vfs;
}

platform::FileWatcher& Runtime::GetFileWatcher() noexcept {
    return Self->Watcher;
}

const platform::FileWatcher& Runtime::GetFileWatcher() const noexcept {
    return Self->Watcher;
}

asset::AssetManager& Runtime::GetAssetManager() noexcept {
    return Self->Assets;
}

const asset::AssetManager& Runtime::GetAssetManager() const noexcept {
    return Self->Assets;
}

world::World& Runtime::GetWorld() noexcept {
    return Self->ActiveWorld;
}

const world::World& Runtime::GetWorld() const noexcept {
    return Self->ActiveWorld;
}

world::TuningStore& Runtime::GetTuning() noexcept {
    return Self->Tuning;
}

const world::TuningStore& Runtime::GetTuning() const noexcept {
    return Self->Tuning;
}

world::TuningDomainRegistry& Runtime::GetTuningRegistry() noexcept {
    return Self->TuningRegistry;
}

const world::TuningDomainRegistry& Runtime::GetTuningRegistry() const noexcept {
    return Self->TuningRegistry;
}

gameplay::IGameModule* Runtime::GetGameModule() const noexcept {
    return Self->Config.GameModule;
}

bool Runtime::IsSceneGameModuleMismatched() const noexcept {
    return Self->SceneGameModuleMismatch;
}

platform::InputActionMap& Runtime::GetInputActions() noexcept {
    return Self->InputActions;
}

const platform::InputActionMap& Runtime::GetInputActions() const noexcept {
    return Self->InputActions;
}

physics::PhysicsWorld& Runtime::GetPhysics() noexcept {
    return Self->Physics;
}

const physics::PhysicsWorld& Runtime::GetPhysics() const noexcept {
    return Self->Physics;
}

anim::AnimationSystem& Runtime::GetAnimation() noexcept {
    return Self->Animation;
}

const anim::AnimationSystem& Runtime::GetAnimation() const noexcept {
    return Self->Animation;
}

audio::AudioEngine& Runtime::GetAudio() noexcept {
    return Self->Audio;
}

const audio::AudioEngine& Runtime::GetAudio() const noexcept {
    return Self->Audio;
}

world::SystemScheduler& Runtime::GetSystems() noexcept {
    return Self->Systems;
}

const world::SystemScheduler& Runtime::GetSystems() const noexcept {
    return Self->Systems;
}

CameraRigSystem& Runtime::GetCameraRig() noexcept {
    return Self->CameraRig;
}

ToonLookStore& Runtime::GetToonLook() noexcept {
    return Self->ToonLook;
}

const ToonLookStore& Runtime::GetToonLook() const noexcept {
    return Self->ToonLook;
}

PostProcessLookStore& Runtime::GetPostProcessLook() noexcept {
    return Self->PostProcessLook;
}

const PostProcessLookStore& Runtime::GetPostProcessLook() const noexcept {
    return Self->PostProcessLook;
}

EnvironmentLookStore& Runtime::GetEnvironmentLook() noexcept {
    return Self->EnvironmentLook;
}

const EnvironmentLookStore& Runtime::GetEnvironmentLook() const noexcept {
    return Self->EnvironmentLook;
}

const CameraRigSystem& Runtime::GetCameraRig() const noexcept {
    return Self->CameraRig;
}

render::Renderer* Runtime::GetRenderer() noexcept {
    return Self->RendererLayer.get();
}

const render::Renderer* Runtime::GetRenderer() const noexcept {
    return Self->RendererLayer.get();
}

core::LinearAllocator& Runtime::GetFrameAllocator() noexcept {
    return *Self->FrameAllocator;
}

const RuntimeConfig& Runtime::GetConfig() const noexcept {
    return Self->Config;
}

const RuntimeStats& Runtime::GetStats() const noexcept {
    return Self->Stats;
}

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
bool Runtime::Initialize(const RuntimeConfig& InConfig) {
    if (Self->Initialized) {
        return true;
    }

    if (InConfig.FixedTimestepSec <= 0.0) {
        PLANA_LOG_ERROR("Runtime", "Invalid FixedTimestepSec: {}", InConfig.FixedTimestepSec);
        return false;
    }

    Self->Config = InConfig;
    Self->Stats = RuntimeStats{};
    for (auto& CallbackList : Self->StageCallbacks) {
        CallbackList.clear();
    }
    Self->BoundaryHooks.clear();
    Self->InBoundaryHook = false;
    Self->FreeCameraEnabled = true;
    Self->SimulationInputSuppressed = false;
    Self->SceneGameModuleMismatch = false;
    Self->WatchedSceneLogicalPath.clear();
    Self->WatchedTuningLogicalPath.clear();
    Self->WatchedManifestLogicalPath.clear();
    Self->LastLoadedSceneText.clear();

    const usize ArenaBytes = std::max<usize>(Self->Config.FrameArenaBytes, 4096);
    Self->FrameAllocator = std::make_unique<core::LinearAllocator>(ArenaBytes);

    platform::VfsConfig VfsConfig{};
    VfsConfig.CustomContentRoot = Self->Config.ContentRootDirectory;
    VfsConfig.CaptureDirectory = Self->Config.CaptureDirectory;
    // The game module's own content folder (games/<project>/content) becomes 'game://'.
    VfsConfig.GameProjectName =
        (Self->Config.GameModule != nullptr) ? std::string(Self->Config.GameModule->GetProjectName()) : std::string{};
    VfsConfig.GameContentRoot = Self->Config.GameContentRootDirectory;
    VfsConfig.AllowPhysicalPathFallback = Self->Config.AllowPhysicalPaths;
    // Every failure below unwinds through this one rollback, which tears down exactly the stages
    // that came up (in reverse order), so a failed Initialize leaves the Runtime re-initializable.
    InitializationRollback Rollback{};
    const auto AbortInitialize = [this, &Rollback]() {
        RollBackInitialize(Rollback);
        return false;
    };

    if (!Self->Vfs.Initialize(VfsConfig)) {
        return AbortInitialize();
    }
    Rollback.VfsUp = true;
    Self->Watcher.Clear();
    Self->Particles.GetEffects().Clear();
    Self->Particles.GetEffects().SetFileSystem(&Self->Vfs);

    Self->Jobs.Initialize(Self->Config.WorkerThreads);
    Rollback.JobsUp = true;
    if (!Self->Assets.Initialize(Self->Vfs, Self->Jobs, Self->Config.AssetManifestPath)) {
        return AbortInitialize();
    }
    Rollback.AssetsUp = true;
    if (Self->Config.EnableHotReload && !Self->Config.AssetManifestPath.empty()) {
        const std::string ManifestPhysics = Self->Vfs.ResolveReadPath(Self->Config.AssetManifestPath);
        if (!ManifestPhysics.empty()) {
            Self->WatchedManifestLogicalPath = Self->Config.AssetManifestPath;
            (void)Self->Watcher.WatchFile(Self->WatchedManifestLogicalPath, ManifestPhysics);
        }
    }

    Self->ActiveWorld.Clear();
    Self->ActiveWorld.SetDeterministicSeed(Self->Config.RandomSeed);

    if (!Self->Physics.Initialize(Self->Jobs, &Self->Assets)) {
        return AbortInitialize();
    }
    Rollback.PhysicsUp = true;

    // Mixing is offline (miniaudio noDevice) in every mode, so simulation never depends on the machine. Window mode
    // also plays the mixed frames on the sound card (output ring) and lets its level pace the ticks. The clock
    // resource starts at frame 0 with the engine.
    {
        std::string AudioError;
        if (!Self->Audio.Initialize(audio::AudioEngineConfig{}, AudioError)) {
            PLANA_LOG_ERROR("Runtime", "Audio engine failed to initialize: {}", AudioError);
            return AbortInitialize();
        }
        Rollback.AudioUp = true;
        Self->ActiveWorld.SetResource(world::AudioClock{.SampleRate = Self->Audio.GetSampleRate()});
        if (Self->Config.Mode == RuntimeMode::Window && Self->Config.EnableAudioDevice) {
            const u32 Prefill = audio::AudioPacerConfig{}.TargetBufferedFrames;
            if (!Self->Audio.StartDevice(Self->Config.AudioDeviceRingFrames, Prefill, AudioError)) {
                PLANA_LOG_WARN("Runtime", "No audio output, ticks follow the OS clock: {}", AudioError);
            }
        }
    }
    Self->Animation.ResetState();
    Self->Particles.Clear();
    Self->Animation.GetGraphStore() = anim::AnimationGraphStore{};
    Self->Animation.GetSpringBoneTuning().ResetDefaults();
    Self->Physics.GetRagdollTuning().ResetDefaults();
    Self->InputActions.ResetDefaults();
    Self->CameraRig.GetTuning().ResetDefaults();
    Self->ToonLook.ResetDefaults();
    Self->PostProcessLook.ResetDefaults();
    Self->EnvironmentLook.ResetDefaults();
    RegisterCoreTuningDomains();

    auto LoadRegisteredDomainsFrom = [&](usize StartIndex) {
        const auto Entries = Self->TuningRegistry.GetEntries();
        for (usize Index = StartIndex; Index < Entries.size(); ++Index) {
            const world::TuningDomainEntry& Entry = Entries[Index];
            if (Entry.Name == "engine" || Entry.ConfigPath.empty() || !Entry.LoadFromFileFunction) {
                continue;
            }
            if (!Self->Vfs.Exists(Entry.ConfigPath)) {
                continue;
            }
            std::string Error;
            if (!Entry.LoadFromFileFunction(Self->Vfs, Entry.ConfigPath, Error)) {
                PLANA_LOG_WARN("Runtime", "Optional config '{}' failed validation: {}", Entry.ConfigPath, Error);
                continue;
            }
            if (Self->Config.EnableHotReload) {
                const std::string PhysicsPath = Self->Vfs.ResolveReadPath(Entry.ConfigPath);
                if (!PhysicsPath.empty()) {
                    (void)Self->Watcher.WatchFile(Entry.ConfigPath, PhysicsPath);
                }
            }
        }
    };

    // Load core engine tuning configs BEFORE GameModule::OnInitialize so game modules can safely
    // layer custom input contexts, profiles, or overrides without being clobbered.
    const usize CoreDomainCount = Self->TuningRegistry.GetEntries().size();
    LoadRegisteredDomainsFrom(0u);

    if (Self->Config.GameModule != nullptr) {
        Self->Config.GameModule->OnRegisterComponents(Self->ActiveWorld);
        gameplay::GameModuleContext GameContext = MakeGameContext();
        if (!Self->Config.GameModule->OnInitialize(GameContext)) {
            PLANA_LOG_ERROR("Runtime", "GameModule '{}' failed OnInitialize", Self->Config.GameModule->GetName());
            return AbortInitialize();
        }
        Rollback.GameModuleUp = true;
    }

    // Load any game-module tuning domains registered during GameModule::OnInitialize.
    LoadRegisteredDomainsFrom(CoreDomainCount);

    if (!RegisterEngineSystems()) {
        return AbortInitialize();
    }

    const bool WantWindowGraphics =
        (Self->Config.Mode == RuntimeMode::Window) && (Self->Config.Graphics != GraphicsMode::Disabled);
    const bool WantHeadlessGraphics =
        (Self->Config.Mode == RuntimeMode::Headless) && (Self->Config.Graphics == GraphicsMode::Enabled);
    const bool AttemptGraphics = WantWindowGraphics || WantHeadlessGraphics;
    const bool RequireGraphics = (Self->Config.Graphics == GraphicsMode::Enabled);

    platform::PlatformConfig PlatformConfig{};
    PlatformConfig.Mode = (Self->Config.Mode == RuntimeMode::Headless) ? platform::PlatformMode::Headless
                                                                       : platform::PlatformMode::Window;
    PlatformConfig.Window = Self->Config.Window;
    if (WantWindowGraphics) {
        PlatformConfig.Window.VulkanSurface = true;
    }

    if (!Self->PlatformLayer.Initialize(PlatformConfig)) {
        return AbortInitialize();
    }
    Rollback.PlatformUp = true;

    if (AttemptGraphics) {
        auto CandidateRenderer = std::make_unique<render::Renderer>();
        render::RendererConfig RenderConfig{};
        RenderConfig.Width = Self->PlatformLayer.GetWindowWidth();
        RenderConfig.Height = Self->PlatformLayer.GetWindowHeight();
        RenderConfig.EnableValidation = Self->Config.EnableGpuValidation;
        RenderConfig.EnableSwapchain = (Self->Config.Mode == RuntimeMode::Window);
        RenderConfig.EnableVSync = Self->Config.EnableVSync;
        RenderConfig.DemoScene = Self->Config.DemoScene;
        RenderConfig.TargetPlatform = &Self->PlatformLayer;
        RenderConfig.Assets = &Self->Assets;
        RenderConfig.ShaderSearchDirectory = Self->Config.ShaderSearchDirectory;

        if (CandidateRenderer->Initialize(RenderConfig)) {
            Self->RendererLayer = std::move(CandidateRenderer);
            WatchShaderSources();
        } else if (RequireGraphics) {
            PLANA_LOG_ERROR("Runtime", "Required Vulkan 1.3 Renderer failed to initialize");
            return AbortInitialize();
        } else {
            PLANA_LOG_WARN("Runtime", "Vulkan 1.3 Renderer unavailable; continuing without GPU rendering");
        }
    }

    Self->Stepper = core::FixedTimestepStepper(Self->Config.FixedTimestepSec);
    Self->Stepper.Reset();
    Self->Pacer = core::FramePacer(Self->Config.FixedTimestepSec);
    Self->WallTimer.Reset();
    Self->FrameTimer.Reset();
    Self->HotReloadPollTimer.Reset();
    Self->AccumulatedLookDelta = core::Vec2{0.0f, 0.0f};
    Self->Latch.Reset();
    Self->RightMouseLooking = false;

    Self->Initialized = true;

    // Load optional declarative tuning config (or default engine://config/engine_tuning.json if present).
    if (!Self->Config.TuningConfigPath.empty()) {
        std::string TuningError;
        if (!LoadTuning(Self->Config.TuningConfigPath, TuningError)) {
            PLANA_LOG_ERROR(
                "Runtime",
                "Failed to load tuning config '{}': {}",
                Self->Config.TuningConfigPath,
                TuningError
            );
            Shutdown();
            return false;
        }
    } else if (Self->Vfs.Exists("engine://config/engine_tuning.json")) {
        std::string IgnoredError;
        (void)LoadTuning("engine://config/engine_tuning.json", IgnoredError);
    }

    // Load optional initial .scene.json if provided.
    if (!Self->Config.InitialScenePath.empty()) {
        std::string SceneError;
        if (!LoadScene(Self->Config.InitialScenePath, SceneError)) {
            PLANA_LOG_ERROR(
                "Runtime",
                "Failed to load initial scene '{}': {}",
                Self->Config.InitialScenePath,
                SceneError
            );
            Shutdown();
            return false;
        }
    }

    // Reset frame delta timer AFTER asset/shader/scene initialization so Frame 0 doesn't burst
    // multiple fixed ticks in Window mode.
    Self->FrameTimer.Reset();

    PLANA_LOG_INFO(
        "Runtime",
        "Initialized Runtime '{}' (mode={}, graphics={}, workers={}, dt={:.4f}s, seed=0x{:X})",
        Self->Config.InstanceName,
        Self->Config.Mode == RuntimeMode::Headless ? "Headless" : "Window",
        IsGraphicsActive(),
        Self->Jobs.GetWorkerCount(),
        Self->Config.FixedTimestepSec,
        Self->Config.RandomSeed
    );
    return true;
}

void Runtime::RollBackInitialize(const InitializationRollback& Rollback) {
    // Mirrors Shutdown(): the game module goes first while every engine subsystem is still alive.
    if (Rollback.GameModuleUp && Self->Config.GameModule != nullptr) {
        gameplay::GameModuleContext GameContext = MakeGameContext();
        Self->Config.GameModule->OnShutdown(GameContext);
    }
    Self->TuningRegistry.Clear();
    (void)Self->Systems.RemoveSystemsWithPrefix("");
    (void)Self->ActiveWorld.RemoveResource<gameplay::GameModuleContext>();
    (void)Self->ActiveWorld.RemoveResource<gameplay::GameStepInfo>();
    (void)Self->ActiveWorld.RemoveResource<world::AudioClock>();
    ReleaseTimelines();
    if (Rollback.AudioUp) {
        Self->Audio.Shutdown();
    }

    if (Rollback.AssetsUp) {
        Self->Assets.Shutdown();
    }
    Self->Animation.ResetState();
    Self->Particles.Clear();
    if (Rollback.PhysicsUp) {
        Self->Physics.Shutdown();
    }
    if (Rollback.JobsUp) {
        Self->Jobs.Shutdown();
    }
    Self->ActiveWorld.Clear();
    Self->Watcher.Clear();
    Self->ShaderWatcher.Clear();
    if (Rollback.VfsUp) {
        Self->Vfs.Shutdown();
    }
    if (Rollback.PlatformUp) {
        Self->PlatformLayer.Shutdown();
    }
    Self->FrameAllocator.reset();
}

void Runtime::Shutdown() {
    if (!Self->Initialized) {
        return;
    }

    if (Self->Config.GameModule != nullptr) {
        gameplay::GameModuleContext GameContext = MakeGameContext();
        Self->Config.GameModule->OnShutdown(GameContext);
    }
    Self->TuningRegistry.Clear();

    Self->Assets.Shutdown();
    if (Self->RendererLayer) {
        Self->RendererLayer->Shutdown();
        Self->RendererLayer.reset();
    }
    (void)Self->Systems.RemoveSystemsWithPrefix("");
    (void)Self->ActiveWorld.RemoveResource<gameplay::GameModuleContext>();
    (void)Self->ActiveWorld.RemoveResource<gameplay::GameStepInfo>();
    Self->Animation.ResetState();
    Self->Particles.Clear();
    (void)Self->ActiveWorld.RemoveResource<world::AudioClock>();
    ReleaseTimelines();
    Self->Audio.Shutdown();
    Self->Physics.Shutdown();
    Self->Jobs.Shutdown();
    Self->ActiveWorld.Clear();
    Self->Watcher.Clear();
    Self->ShaderWatcher.Clear();
    Self->Vfs.Shutdown();
    Self->PlatformLayer.Shutdown();
    if (Self->FrameAllocator) {
        Self->Stats.PeakFrameArenaBytes =
            std::max(Self->Stats.PeakFrameArenaBytes, Self->FrameAllocator->GetPeakBytes());
        Self->FrameAllocator.reset();
    }
    for (auto& CallbackList : Self->StageCallbacks) {
        CallbackList.clear();
    }
    Self->BoundaryHooks.clear();
    Self->MotionHistory.Clear();
    Self->Latch.Reset();
    Self->SimulationPaused = false;
    Self->PendingSimulationSteps = 0;
    Self->InBoundaryHook = false;
    Self->InRenderSync = false;

    Self->Initialized = false;
    PLANA_LOG_INFO(
        "Runtime",
        "Shutdown complete ({} frames, {} sim ticks)",
        Self->Stats.FramesExecuted,
        Self->Stats.SimTicksExecuted
    );
}

bool Runtime::IsGraphicsActive() const noexcept {
    return Self->RendererLayer != nullptr && Self->RendererLayer->IsInitialized();
}

u64 Runtime::RegisterStageCallback(FrameStage Stage, StageCallback Callback) {
    const auto StageIndex = static_cast<usize>(Stage);
    PLANA_ASSERT(StageIndex < Self->StageCallbacks.size(), "Invalid FrameStage index");
    if (StageIndex >= Self->StageCallbacks.size() || !Callback) {
        return 0ULL;
    }
    const u64 Id = Self->NextCallbackId++;
    Self->StageCallbacks[StageIndex].push_back(
        Impl::StageCallbackEntry{
            .Id = Id,
            .Callback = std::move(Callback),
        }
    );
    return Id;
}

void Runtime::UnregisterStageCallback(FrameStage Stage, u64 CallbackId) {
    const auto StageIndex = static_cast<usize>(Stage);
    if (CallbackId == 0ULL || StageIndex >= Self->StageCallbacks.size()) {
        return;
    }
    std::erase_if(Self->StageCallbacks[StageIndex], [CallbackId](const Impl::StageCallbackEntry& Item) {
        return Item.Id == CallbackId;
    });
}

u64 Runtime::RegisterFrameBoundaryHook(FrameBoundaryHook Hook) {
    if (!Hook) {
        return 0ULL;
    }
    const u64 Id = Self->NextCallbackId++;
    Self->BoundaryHooks.push_back(
        Impl::BoundaryHookEntry{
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
    std::erase_if(Self->BoundaryHooks, [HookId](const Impl::BoundaryHookEntry& Item) {
        return Item.Id == HookId;
    });
}

void Runtime::SetSceneMode(render::DemoSceneKind Kind) noexcept {
    Self->Config.DemoScene = Kind;
    if (Self->RendererLayer != nullptr) {
        Self->RendererLayer->SetDemoScene(Kind);
    }
}

bool Runtime::RenderAndCaptureOffscreen(render::ImageRgba8& OutImage, bool WaitForAssets) {
    if (!IsGraphicsActive()) {
        return false;
    }

    if (Self->Config.DemoScene == render::DemoSceneKind::WorldScene) {
        Self->Animation.Step(Self->ActiveWorld, Self->Assets, Self->Jobs, 0.0f, WaitForAssets);
        render::RenderScene Scene = BuildWorldRenderScene({.WaitForAssets = WaitForAssets});
        if (WaitForAssets) {
            Scene.PostProcess.ForceInstantExposure = true;
        }
        Self->RendererLayer->SetRenderScene(std::move(Scene));
    } else {
        Self->RendererLayer
            ->SyncDemoScene(Self->Stats.FramesExecuted, Self->Stats.SimTicksExecuted, Self->Config.FixedTimestepSec);
    }
    if (!Self->InRenderSync) {
        const FrameContext CaptureContext{
            .FrameIndex = Self->Stats.FramesExecuted,
            .SimTick = Self->Stats.SimTicksExecuted,
            .FixedDeltaSec = Self->Config.FixedTimestepSec,
            .FrameDeltaSec = Self->Config.FixedTimestepSec,
            .InterpolationAlpha = 1.0,
            .RandomSeed = Self->Config.RandomSeed,
        };
        InvokeStage(FrameStage::RenderSync, CaptureContext);
    }
    if (!Self->RendererLayer->RenderFrame(true)) {
        return false;
    }
    return Self->RendererLayer->CaptureOffscreenImage(OutImage);
}

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
bool Runtime::StepFrame() {
    PLANA_PROFILE_SCOPE("Runtime::StepFrame");
    if (!Self->Initialized || Self->PlatformLayer.ShouldQuit()) {
        return false;
    }

    if (!Self->InBoundaryHook && !Self->BoundaryHooks.empty()) {
        struct ScopedBoundaryFlag {
            bool& Flag;
            ~ScopedBoundaryFlag() {
                Flag = false;
            }
        } Guard{.Flag = Self->InBoundaryHook};
        Self->InBoundaryHook = true;
        const std::vector<Impl::BoundaryHookEntry> HooksCopy = Self->BoundaryHooks;
        for (const Impl::BoundaryHookEntry& Entry : HooksCopy) {
            if (Entry.Hook) {
                Entry.Hook();
            }
        }
        if (Self->PlatformLayer.ShouldQuit()) {
            return false;
        }
    }

    core::Timer StepWallTimer;
    Self->FrameAllocator->Reset();

    const f64 MeasuredDeltaSec = Self->FrameTimer.LapSec();
    const bool UseDeterministicDelta = Self->Config.DeterministicClock && (Self->Config.Mode == RuntimeMode::Headless);
    const bool UsePacer =
        !UseDeterministicDelta && Self->Config.Mode == RuntimeMode::Window && Self->Config.EnableVSync;
    // With a sound card, its ring level nudges how much wall time the fixed stepper sees, so ticks (which mix the
    // audio) run at the device's rate instead of drifting against it.
    f64 FrameDeltaSec = MeasuredDeltaSec;
    if (Self->Audio.IsDeviceRunning() && !Self->Audio.IsOutputSuspended()) {
        const f64 TickFrames = Self->Config.FixedTimestepSec * static_cast<f64>(audio::DefaultSampleRate);
        const audio::AudioPacerConfig PacerConfig{.DeadZoneFrames = UsePacer ? static_cast<u32>(TickFrames) : 0u};
        FrameDeltaSec *= audio::ComputeAudioPaceScale(Self->Audio.GetOutputBufferedFrames(), PacerConfig);
    }
    if (UseDeterministicDelta) {
        FrameDeltaSec = Self->Config.FixedTimestepSec;
    } else if (UsePacer) {
        // Vsync blocks the loop in bursts while the display shows every frame for one refresh.
        FrameDeltaSec = Self->Pacer.Advance(FrameDeltaSec);
    }

    const u64 CurrentFrame = Self->Stats.FramesExecuted;
    std::array<f64, static_cast<usize>(FrameStage::Count)> CurrentStageMs{};

    // 1. Input & Live Hot-Reload stage (default: poll every frame in Headless, every 100ms in Window)
    core::Timer StageTimer;
    {
        PLANA_PROFILE_SCOPE("Stage::Input");
        const u32 PollIntervalMs =
            Self->Config.HotReloadPollIntervalMs.value_or((Self->Config.Mode == RuntimeMode::Headless) ? 0u : 100u);
        if (PollIntervalMs == 0u || Self->HotReloadPollTimer.ElapsedMs() >= static_cast<f64>(PollIntervalMs)) {
            Self->HotReloadPollTimer.Reset();
            (void)PollHotReload();
            (void)PollShaderHotReload();
        }
    }
    const platform::InputFrame Input =
        Self->PlatformLayer.PollEvents(Self->Stats.SimTicksExecuted, static_cast<f32>(FrameDeltaSec));
    if (Input.QuitRequested) {
        return false;
    }

    // Throttle CPU spin when SDL window is minimized (0x0 pixel extent).
    if (Self->Config.Mode == RuntimeMode::Window &&
        (Self->PlatformLayer.GetWindowWidth() == 0 || Self->PlatformLayer.GetWindowHeight() == 0)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(8));
    }

    FrameContext Context{
        .FrameIndex = CurrentFrame,
        .SimTick = Self->Stats.SimTicksExecuted,
        .FixedDeltaSec = Self->Config.FixedTimestepSec,
        .FrameDeltaSec = FrameDeltaSec,
        .InterpolationAlpha = 0.0,
        .RandomSeed = Self->Config.RandomSeed,
        .Input = Input,
    };

    InvokeStage(FrameStage::Input, Context);
    if (Self->SimulationInputSuppressed) {
        Context.Input.ClearControls();
        Self->Latch.Reset();
    }

    UpdateMouseLock(Context.Input);
    const bool MouseLocked = Self->PlatformLayer.IsMouseLocked();
    Self->Latch.Accumulate(
        Context.Input,
        !Self->SimulationInputSuppressed &&
            (MouseLocked ||
             (Self->FreeCameraEnabled &&
              (Self->Config.Mode == RuntimeMode::Headless ||
               Context.Input.IsDown(platform::InputButton::SecondaryAction))))
    );

    if (Self->FreeCameraEnabled && Context.Input.IsDown(platform::InputButton::SecondaryAction)) {
        Self->AccumulatedLookDelta += Context.Input.LookDelta;
        Self->RightMouseLooking = true;
    } else {
        Self->AccumulatedLookDelta = core::Vec2{0.0f, 0.0f};
        Self->RightMouseLooking = false;
    }

    if (!UseDeterministicDelta && Self->FreeCameraEnabled && !Self->SimulationInputSuppressed) {
        platform::InputFrame CameraInput = Context.Input;
        if (!Self->RightMouseLooking) {
            CameraInput.LookDelta = core::Vec2{0.0f, 0.0f};
        }
        Self->AccumulatedLookDelta = core::Vec2{0.0f, 0.0f};
        ApplyFreeCameraInput(CameraInput, std::clamp(FrameDeltaSec, 0.0, 0.1));
    }
    CurrentStageMs[static_cast<usize>(FrameStage::Input)] += StageTimer.LapSec() * 1000.0;

    // 2. Fixed-timestep simulation pipeline. Fast forward feeds the stepper more time (more ticks at the normal
    // step; not on the deterministic clock, which keeps one tick per frame); slow motion shortens each tick's dt.
    const f64 FastForward = UseDeterministicDelta ? 1.0 : std::max(1.0, Self->PlaySpeed);
    const f64 SlowMotion = std::min(1.0, Self->PlaySpeed);
    const core::FixedStepResult StepResult = Self->Stepper.Advance(FrameDeltaSec * FastForward);
    f64 TickGameTimeSec = 0.0;
    for (u32 TickOffset = 0; TickOffset < StepResult.Ticks; ++TickOffset) {
        PLANA_PROFILE_SCOPE("Runtime::FixedTick");
        // A paused tick runs every system with zero dt; a requested single step runs at normal speed.
        const bool SteppingWhilePaused = Self->SimulationPaused && Self->PendingSimulationSteps > 0;
        if (SteppingWhilePaused) {
            --Self->PendingSimulationSteps;
        }
        const bool TickPaused = Self->SimulationPaused && !SteppingWhilePaused;
        const f64 SimSpeed = TickPaused ? 0.0 : Self->Tuning.GetEngineParams().SimulationSpeedScale * SlowMotion;
        const f64 EffectiveSimDeltaSec = std::max(0.0, Self->Config.FixedTimestepSec * SimSpeed);
        Context.SimTick = Self->Stats.SimTicksExecuted;
        Context.Input.Tick = Context.SimTick;
        Context.Input.DeltaSec = static_cast<f32>(Self->Config.FixedTimestepSec);

        core::Vec2 TickRigLookDelta{0.0f, 0.0f};
        if (TickOffset == 0) {
            TickRigLookDelta = Self->Latch.ConsumeInto(Context.Input);
        } else {
            Context.Input.PressedMask = 0;
            Context.Input.ReleasedMask = 0;
            Context.Input.KeysPressedMask = {};
            Context.Input.KeysReleasedMask = {};
            Context.Input.ScrollDelta = 0.0f;
        }

        StageTimer.Reset();
        if (UseDeterministicDelta) {
            if (TickOffset == 0 && Self->RightMouseLooking) {
                Context.Input.LookDelta = Self->AccumulatedLookDelta;
                Self->AccumulatedLookDelta = core::Vec2{0.0f, 0.0f};
            } else {
                Context.Input.LookDelta = core::Vec2{0.0f, 0.0f};
            }
            if (Self->FreeCameraEnabled) {
                ApplyFreeCameraInput(Context.Input, Self->Config.FixedTimestepSec);
            }
        } else {
            Context.Input.LookDelta = core::Vec2{0.0f, 0.0f};
        }

        platform::InputFrame ActionInput = Context.Input;
        ActionInput.LookDelta = TickRigLookDelta;
        Self->CurrentTick.Resolved = Self->InputActions.Evaluate(ActionInput);
        if (Self->Config.DemoScene == render::DemoSceneKind::WorldScene) {
            gameplay::GameStepInfo GameStep{};
            GameStep.SimTick = Context.SimTick;
            GameStep.DeltaSec = EffectiveSimDeltaSec;  // 0 on a paused tick: game systems skip it.
            GameStep.ResolvedInput = &Self->CurrentTick.Resolved;
            Self->ActiveWorld.SetResource(GameStep);
        } else {
            (void)Self->ActiveWorld.RemoveResource<gameplay::GameStepInfo>();
        }
        Self->CurrentTick.EffectiveSimDeltaSec = EffectiveSimDeltaSec;
        TickGameTimeSec += EffectiveSimDeltaSec;
        Self->CurrentTick.SimSpeed = SimSpeed;
        Self->CurrentTick.RealTime = std::abs(SimSpeed - 1.0) < 1.0e-6 && FastForward <= 1.0;
        Self->CurrentTick.UseDeterministicDelta = UseDeterministicDelta;

        // Engine and game systems run from the SystemScheduler (RegisterEngineSystems); stage
        // callbacks keep running after each stage's systems, followed by the deferred command flush.
        world::SystemContext SystemContext{
            .TargetWorld = &Self->ActiveWorld,
            .Stage = world::SystemStage::Input,
            .FrameIndex = Context.FrameIndex,
            .SimTick = Context.SimTick,
            .DeltaSec = EffectiveSimDeltaSec,
        };
        (void)Self->Systems.RunStage(world::SystemStage::Input, SystemContext);
        (void)Self->Systems.RunStage(world::SystemStage::PrePhysics, SystemContext);
        InvokeStage(FrameStage::PrePhysics, Context);
        CurrentStageMs[static_cast<usize>(FrameStage::PrePhysics)] += StageTimer.LapSec() * 1000.0;
        (void)Self->Systems.RunStage(world::SystemStage::Physics, SystemContext);
        InvokeStage(FrameStage::Physics, Context);
        CurrentStageMs[static_cast<usize>(FrameStage::Physics)] += StageTimer.LapSec() * 1000.0;
        (void)Self->Systems.RunStage(world::SystemStage::TransformSync, SystemContext);
        InvokeStage(FrameStage::TransformSync, Context);
        CurrentStageMs[static_cast<usize>(FrameStage::TransformSync)] += StageTimer.LapSec() * 1000.0;
        (void)Self->Systems.RunStage(world::SystemStage::PostPhysics, SystemContext);
        InvokeStage(FrameStage::PostPhysics, Context);
        Self->ActiveWorld.FlushCommands();
        CurrentStageMs[static_cast<usize>(FrameStage::PostPhysics)] += StageTimer.LapSec() * 1000.0;
        (void)Self->Systems.RunStage(world::SystemStage::Animation, SystemContext);
        InvokeStage(FrameStage::Animation, Context);
        CurrentStageMs[static_cast<usize>(FrameStage::Animation)] += StageTimer.LapSec() * 1000.0;

        Context.Input.PressedMask = 0;
        Context.Input.ReleasedMask = 0;
        ++Self->Stats.SimTicksExecuted;
    }

    if (StepResult.Ticks == 0 && Self->Config.DemoScene == render::DemoSceneKind::WorldScene) {
        Self->Animation.Step(Self->ActiveWorld, Self->Assets, Self->Jobs, 0.0f, UseDeterministicDelta);
    }

    // Particles move smoothly with the frame time at the play speed; while paused only single-stepped ticks move them.
    Self->ParticleFrameDeltaSec = Self->SimulationPaused
        ? TickGameTimeSec
        : FrameDeltaSec * FastForward * SlowMotion * Self->Tuning.GetEngineParams().SimulationSpeedScale;

    // 3. Render extraction & submission pipeline
    Context.SimTick = Self->Stats.SimTicksExecuted;
    Context.InterpolationAlpha = StepResult.Alpha;
    StageTimer.Reset();
    {
        PLANA_PROFILE_SCOPE("Stage::RenderSync");
        world::SystemContext FrameSystemContext{
            .TargetWorld = &Self->ActiveWorld,
            .Stage = world::SystemStage::RenderSync,
            .FrameIndex = Context.FrameIndex,
            .SimTick = Context.SimTick,
            .DeltaSec = FrameDeltaSec,
        };
        (void)Self->Systems.RunStage(world::SystemStage::RenderSync, FrameSystemContext);
        InvokeStage(FrameStage::RenderSync, Context);
    }
    CurrentStageMs[static_cast<usize>(FrameStage::RenderSync)] += StageTimer.LapSec() * 1000.0;

    {
        PLANA_PROFILE_SCOPE("Stage::Render");
        InvokeStage(FrameStage::Render, Context);
        if (IsGraphicsActive()) {
            if (!Self->RendererLayer->RenderFrame(false)) {
                PLANA_LOG_ERROR("Runtime", "Renderer::RenderFrame failed on frame {}", CurrentFrame);
                return false;
            }
        }
    }
    CurrentStageMs[static_cast<usize>(FrameStage::Render)] += StageTimer.LapSec() * 1000.0;

    const f64 FrameWallMs = StepWallTimer.ElapsedMs();
    ++Self->Stats.FramesExecuted;
    const bool IsTimedFrame = Self->Stats.FramesExecuted > Self->Config.TimingWarmupFrames;
    Self->Stats.LastFrameTimeMs = FrameWallMs;
    if (IsTimedFrame) {
        ++Self->Stats.TimedFrames;
        Self->Stats.TotalWallTimeMs += FrameWallMs;
        Self->Stats.MaxFrameTimeMs = std::max(Self->Stats.MaxFrameTimeMs, FrameWallMs);
        if (FrameWallMs > GetLongFrameThresholdMs()) {
            ++Self->Stats.LongFrames;
        }
        Self->Stats.AverageFrameTimeMs = Self->Stats.TotalWallTimeMs / static_cast<f64>(Self->Stats.TimedFrames);
    }
    Self->Stats.LastFrameArenaBytes = Self->FrameAllocator->GetUsedBytes();
    Self->Stats.PeakFrameArenaBytes = std::max(Self->Stats.PeakFrameArenaBytes, Self->FrameAllocator->GetPeakBytes());

    for (usize Index = 0; Index < CurrentStageMs.size(); ++Index) {
        RecordStageDuration(static_cast<FrameStage>(Index), CurrentStageMs[Index], IsTimedFrame);
    }

    PLANA_PROFILE_PLOT("FrameWallMs", FrameWallMs);
    PLANA_PROFILE_FRAME();
    return !Self->PlatformLayer.ShouldQuit();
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
    if (!Self->Initialized) {
        return Self->Stats;
    }

    while (!Self->PlatformLayer.ShouldQuit()) {
        if (Self->Config.MaxFrames > 0 && Self->Stats.FramesExecuted >= Self->Config.MaxFrames) {
            break;
        }
        if (!StepFrame()) {
            break;
        }
    }

    return Self->Stats;
}

nlohmann::json Runtime::BuildCpuStageTimingsJson() const {
    nlohmann::json CpuStagesJson = nlohmann::json::object();
    for (usize Index = 0; Index < Self->Stats.StageTimings.size(); ++Index) {
        const auto Stage = static_cast<FrameStage>(Index);
        const StageTimingStats& Timing = Self->Stats.StageTimings[Index];
        CpuStagesJson[FrameStageToString(Stage)] = {
            {"last_ms", Timing.LastMs},
            {"avg_ms", Timing.AverageMs},
            {"max_ms", Timing.MaxMs},
        };
    }
    return CpuStagesJson;
}

f64 Runtime::GetLongFrameThresholdMs() const noexcept {
    return Self->Config.FixedTimestepSec * 1500.0;
}

nlohmann::json Runtime::CapturePerformanceSnapshot(bool ResetPeaks, bool IncludeGpu) {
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

    if (!IncludeGpu) {
        GpuJson = {{"graphics_active", IsGraphicsActive()}, {"skipped", true}};
    } else if (IsGraphicsActive()) {
        rhi::Device& Device = Self->RendererLayer->GetDevice();
        Device.WaitIdle();

        const render::RenderFrameStats& RStats = Self->RendererLayer->GetLastFrameStats();
        nlohmann::json PassesArray = nlohmann::json::array();
        for (const rhi::GpuPassTiming& Pass : Device.GetLastGpuPassTimings()) {
            PassesArray.push_back({
                {"name", Pass.Name},
                {"duration_ms", Pass.DurationMs},
            });
        }

        GpuJson = {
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

        const rhi::ValidationStats Value = Device.GetValidationStats();
        ValidationJson = {
            {"enabled", Device.IsValidationEnabled()},
            {"error_count", Value.ErrorCount},
            {"warning_count", Value.WarningCount},
        };
    }

    nlohmann::json Snapshot{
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
         }},
        {"cpu_stages_ms", std::move(CpuStagesJson)},
        {"gpu", std::move(GpuJson)},
        {"memory",
         {
             {"frame_arena_last_bytes", Self->Stats.LastFrameArenaBytes},
             {"frame_arena_peak_bytes", Self->Stats.PeakFrameArenaBytes},
             {"frame_arena_capacity_bytes",
              Self->FrameAllocator != nullptr ? Self->FrameAllocator->GetCapacityBytes() : 0ULL},
         }},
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
        {"validation", std::move(ValidationJson)},
    };

    if (ResetPeaks) {
        Self->Stats.MaxFrameTimeMs = Self->Stats.LastFrameTimeMs;
        Self->Stats.PeakFrameArenaBytes = Self->Stats.LastFrameArenaBytes;
        for (StageTimingStats& Timing : Self->Stats.StageTimings) {
            Timing.MaxMs = Timing.LastMs;
        }
    }

    return Snapshot;
}

nlohmann::json Runtime::Inspect() const {
    nlohmann::json Json{
        {"subsystem", "plana::runtime::Runtime"},
        {"instance_name", Self->Config.InstanceName},
        {"initialized", Self->Initialized},
        {"mode", Self->Config.Mode == RuntimeMode::Headless ? "Headless" : "Window"},
        {"graphics_active", IsGraphicsActive()},
        {"fixed_timestep_sec", Self->Config.FixedTimestepSec},
        {"simulation_paused", Self->SimulationPaused},
        {"play_speed", Self->PlaySpeed},
        {"random_seed", Self->Config.RandomSeed},
        {"agent_ipc_port_configured", Self->Config.AgentIpcPort},
        {"stats",
         {
             {"frames_executed", Self->Stats.FramesExecuted},
             {"timing_warmup_frames", Self->Config.TimingWarmupFrames},
             {"timed_frames", Self->Stats.TimedFrames},
             {"sim_ticks_executed", Self->Stats.SimTicksExecuted},
             {"last_frame_time_ms", Self->Stats.LastFrameTimeMs},
             {"total_wall_time_ms", Self->Stats.TotalWallTimeMs},
             {"avg_frame_time_ms", Self->Stats.AverageFrameTimeMs},
             {"max_frame_time_ms", Self->Stats.MaxFrameTimeMs},
             {"long_frames", Self->Stats.LongFrames},
             {"long_frame_threshold_ms", GetLongFrameThresholdMs()},
             {"peak_frame_arena_bytes", Self->Stats.PeakFrameArenaBytes},
             {"hot_reload_events_applied", Self->Stats.HotReloadEventsApplied},
             {"shader_hot_reloads_applied", Self->Stats.ShaderHotReloadsApplied},
             {"shader_files_watched", Self->ShaderWatcher.GetWatchedCount()},
             {"cpu_stages_ms", BuildCpuStageTimingsJson()},
         }},
        {"job_system", Self->Jobs.Inspect()},
        {"platform", Self->PlatformLayer.Inspect()},
        {"vfs", Self->Vfs.Inspect()},
        {"file_watcher", Self->Watcher.Inspect()},
        {"asset_manager", Self->Assets.Inspect()},
        {"input_actions", Self->InputActions.Inspect()},
        {"physics", Self->Physics.Inspect()},
        {"animation", Self->Animation.Inspect()},
        {"audio", InspectAudio()},
        {"camera_rig", Self->CameraRig.Inspect()},
        {"particles", Self->Particles.Inspect()},
        {"toon_look", Self->ToonLook.Inspect()},
        {"post_process_look", Self->PostProcessLook.Inspect()},
        {"environment_look", Self->EnvironmentLook.Inspect()},
        {"color_lut", Self->LookLutCache.Inspect()},
        {"tuning", Self->Tuning.Inspect()},
        {"world", Self->ActiveWorld.Inspect()},
        {"systems", Self->Systems.Inspect()},
        {"game_module", InspectGameModule()},
    };

    if (Self->RendererLayer != nullptr) {
        Json["renderer"] = Self->RendererLayer->Inspect();
    }
    return Json;
}

nlohmann::json Runtime::InspectAudio() const {
    nlohmann::json Json = Self->Audio.Inspect();
    if (const auto* Clock = Self->ActiveWorld.TryGetResource<world::AudioClock>()) {
        Json["clock"] = {
            {"frames", Clock->Frames},
            {"sample_rate", Clock->SampleRate},
            {"seconds", Clock->GetSec()},
        };
    }
    return Json;
}

nlohmann::json Runtime::InspectGameModule() const {
    gameplay::IGameModule* const Module = Self->Config.GameModule;
    nlohmann::json Json{
        {"active", Module != nullptr ? std::string(Module->GetName()) : std::string{}},
        {"project", Module != nullptr ? std::string(Module->GetProjectName()) : std::string{}},
        {"scene_required", Self->ActiveWorld.GetRequiredGameModule()},
        {"scene_mismatch", Self->SceneGameModuleMismatch},
        {"state", nlohmann::json::object()},
    };
    if (Module != nullptr && Self->Initialized) {
        const gameplay::GameModuleContext Context{
            .ActiveWorld = &Self->ActiveWorld,
            .Physics = gameplay::GamePhysics(Self->Physics),
            .InputContexts = gameplay::GameInputContexts(Self->InputActions),
            .Particles = gameplay::GameParticles(Self->Particles),
            .TuningRegistry = &Self->TuningRegistry,
        };
        Json["state"] = Module->Inspect(Context);
    }
    return Json;
}

void Runtime::InvokeStage(FrameStage Stage, const FrameContext& Context) {
    const auto StageIndex = static_cast<usize>(Stage);
    const bool WasInRenderSync = Self->InRenderSync;
    if (Stage == FrameStage::RenderSync) {
        Self->InRenderSync = true;
    }
    const std::vector<Impl::StageCallbackEntry> Copy = Self->StageCallbacks[StageIndex];
    for (const Impl::StageCallbackEntry& Entry : Copy) {
        if (Entry.Callback) {
            Entry.Callback(Context, Self->Jobs, *Self->FrameAllocator);
        }
    }
    if (Stage < FrameStage::RenderSync) {
        Self->ActiveWorld.FlushCommands();
    }
    Self->InRenderSync = WasInRenderSync;
}

void Runtime::RecordStageDuration(FrameStage Stage, f64 DurationMs, bool IsTimedFrame) noexcept {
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
