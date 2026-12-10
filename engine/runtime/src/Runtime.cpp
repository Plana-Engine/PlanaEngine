#include "plana/runtime/Runtime.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <format>
#include <limits>
#include <memory>
#include <thread>
#include <utility>

#include "HumanoidRuntimeBridge.h"
#include "RuntimeImpl.h"
#include "RuntimeWriteKey.h"
#include "plana/anim/SkinnedMeshRuntimeComponent.h"
#include "plana/audio/AudioPacer.h"
#include "plana/core/Assert.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/core/ScopeExit.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/Player.h"
#include "plana/gameplay/PlayerCharacterInput.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/InputTickLog.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/Time.h"

namespace plana::runtime {

void Runtime::RegisterEngineComponents(world::World& TargetWorld) {
    particles::ParticleSimulation::RegisterComponents(TargetWorld);
    physics::PhysicsWorld::RegisterComponents(TargetWorld);
    anim::AnimationEngine::RegisterComponents(TargetWorld);
    gameplay::CameraRigEngine::RegisterComponents(TargetWorld);
    gameplay::RegisterPlayerCharacterControlComponents(TargetWorld);
    gameplay::RegisterPlayerComponents(TargetWorld);
}

Runtime::Runtime()
    : Self(std::make_unique<Impl>()) {
    RegisterEngineComponents(Self->ActiveWorld);
}

gameplay::GameModuleContext Runtime::MakeGameContext() noexcept {
    return gameplay::GameModuleContext{
        .Physics = gameplay::GamePhysics(Self->Physics),
        .InputContexts = gameplay::GameInputContexts(Self->InputActions),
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

void Runtime::SetFreeCameraEnabled(bool Enabled) noexcept {
    Self->FreeCameraEnabled = Enabled;
}

void Runtime::UpdateMouseLock(platform::InputFrame& Input) {
    platform::Platform& PlatformRef = Self->PlatformLayer;
    if (Self->Config.Mode == RuntimeMode::Headless) {
        return;
    }
    const bool RigWantsLock = Self->CameraRig.WantsMouseLock() && !Self->SimulationInputSuppressed;
    if (PlatformRef.IsMouseLocked()) {
        if (!RigWantsLock) {
            (void)PlatformRef.SetMouseLocked(false);
        }
        return;
    }
    // FreeCameraEnabled is false while DevTools has the pointer outside the game view.
    if (!RigWantsLock || !Self->FreeCameraEnabled || !Input.WasKeyPressed(platform::KeyCode::MouseLeft)) {
        return;
    }
    if (!PlatformRef.SetMouseLocked(true)) {
        return;
    }
    Input.ConsumeKeyPress(platform::KeyCode::MouseLeft);
}

void Runtime::SetSimulationInputSuppressed(bool Suppressed) noexcept {
    Self->SimulationInputSuppressed = Suppressed;
}

bool Runtime::SubmitPlayerInput(u32 Slot, const platform::ResolvedInputActions& Actions) {
    if (Slot == 0u || Slot >= gameplay::MaxPlayerSlots) {
        return false;
    }
    Self->SubmittedPlayerInputs.Slots[Slot] = Actions;
    return true;
}

void Runtime::SetSimulationPaused(bool Paused) noexcept {
    Self->SimulationPaused = Paused;
    if (!Paused) {
        Self->PendingSimulationSteps = 0;
    }
}

void Runtime::RequestFullReload() noexcept {
    Self->FullReloadRequested = true;
}

bool Runtime::IsSimulationPaused() const noexcept {
    return Self->SimulationPaused;
}

void Runtime::SetMaterialOverrides(std::shared_ptr<const render::MaterialOverrideMap> Overrides) noexcept {
    Self->MaterialOverrides = std::move(Overrides);
}

std::shared_ptr<const render::MaterialOverrideMap> Runtime::GetMaterialOverrides() const noexcept {
    return Self->MaterialOverrides;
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

world::EngineTuningStore& Runtime::GetEngineTuning() noexcept {
    return Self->EngineTuning;
}

const world::EngineTuningStore& Runtime::GetEngineTuning() const noexcept {
    return Self->EngineTuning;
}

world::TuningDomainRegistry& Runtime::GetTuningDomainRegistry() noexcept {
    return Self->TuningRegistry;
}

const world::TuningDomainRegistry& Runtime::GetTuningDomainRegistry() const noexcept {
    return Self->TuningRegistry;
}

gameplay::IGameModule* Runtime::GetGameModule() const noexcept {
    return Self->Config.GameModule;
}

bool Runtime::IsSceneGameModuleMismatched() const noexcept {
    return Self->SceneGameModuleMismatch;
}

platform::InputActionMap& Runtime::GetInputActionMap() noexcept {
    return Self->InputActions;
}

const platform::InputActionMap& Runtime::GetInputActionMap() const noexcept {
    return Self->InputActions;
}

physics::PhysicsWorld& Runtime::GetPhysicsWorld() noexcept {
    return Self->Physics;
}

const physics::PhysicsWorld& Runtime::GetPhysicsWorld() const noexcept {
    return Self->Physics;
}

anim::AnimationEngine& Runtime::GetAnimationEngine() noexcept {
    return Self->Animation;
}

const anim::AnimationEngine& Runtime::GetAnimationEngine() const noexcept {
    return Self->Animation;
}

audio::AudioEngine& Runtime::GetAudioEngine() noexcept {
    return Self->Audio;
}

const audio::AudioEngine& Runtime::GetAudioEngine() const noexcept {
    return Self->Audio;
}

world::SystemScheduler& Runtime::GetSystemScheduler() noexcept {
    return Self->Systems;
}

const world::SystemScheduler& Runtime::GetSystemScheduler() const noexcept {
    return Self->Systems;
}

gameplay::CameraRigEngine& Runtime::GetCameraRigEngine() noexcept {
    return Self->CameraRig;
}

RenderTuningStore& Runtime::GetRenderTuning() noexcept {
    return Self->RenderTuning;
}

const RenderTuningStore& Runtime::GetRenderTuning() const noexcept {
    return Self->RenderTuning;
}

ToonTuningStore& Runtime::GetToonTuning() noexcept {
    return Self->ToonTuning;
}

const ToonTuningStore& Runtime::GetToonTuning() const noexcept {
    return Self->ToonTuning;
}

PostProcessTuningStore& Runtime::GetPostProcessTuning() noexcept {
    return Self->PostProcessTuning;
}

const PostProcessTuningStore& Runtime::GetPostProcessTuning() const noexcept {
    return Self->PostProcessTuning;
}

EnvironmentTuningStore& Runtime::GetEnvironmentTuning() noexcept {
    return Self->EnvironmentTuning;
}

const EnvironmentTuningStore& Runtime::GetEnvironmentTuning() const noexcept {
    return Self->EnvironmentTuning;
}

const gameplay::CameraRigEngine& Runtime::GetCameraRigEngine() const noexcept {
    return Self->CameraRig;
}

render::Renderer* Runtime::GetRenderer() noexcept {
    return Self->RendererLayer.get();
}

const render::Renderer* Runtime::GetRenderer() const noexcept {
    return Self->RendererLayer.get();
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
        PLANA_LOG_ERROR(Runtime, "Invalid FixedTimestepSec: {}", InConfig.FixedTimestepSec);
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

    platform::VfsConfig VfsConfig{};
    VfsConfig.CustomContentRoot = Self->Config.ContentRootDirectory;
    VfsConfig.CaptureDirectory = Self->Config.CaptureDirectory;
    // The game module's own content folder (games/<project>/content) becomes 'game://'.
    VfsConfig.GameProjectName =
        (Self->Config.GameModule != nullptr) ? std::string(Self->Config.GameModule->GetName()) : std::string{};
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
    Self->ActiveWorld.GetPrefabs().Clear();
    Self->ActiveWorld.GetPrefabs().SetFileSystem(&Self->Vfs);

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
            PLANA_LOG_ERROR(Runtime, "Audio engine failed to initialize: {}", AudioError);
            return AbortInitialize();
        }
        Rollback.AudioUp = true;
        Self->ActiveWorld.SetResource(world::AudioClock{.SampleRate = Self->Audio.GetSampleRate()});
        // Time and input exist from the start (replaced before every tick and frame), so systems always find them.
        Self->ActiveWorld.SetResource(
            world::FixedTime{
                .StepSec = Self->Config.FixedTimestepSec,
                .DeltaSec = Self->Config.FixedTimestepSec,
                .Deterministic = Self->Config.DeterministicClock && (Self->Config.Mode == RuntimeMode::Headless),
            }
        );
        Self->ActiveWorld.SetResource(world::FrameTime{});
        Self->ActiveWorld.SetResource(world::ActiveCamera{});
        Self->ActiveWorld.SetResource(gameplay::PlayerInputs{});
        if (Self->Config.Mode == RuntimeMode::Window && Self->Config.EnableAudioDevice) {
            const u32 Prefill = audio::AudioPacerConfig{}.TargetBufferedFrames;
            if (!Self->Audio.StartDevice(Self->Config.AudioDeviceRingFrames, Prefill, AudioError)) {
                PLANA_LOG_WARN(Runtime, "No audio output, ticks follow the OS clock: {}", AudioError);
            }
        }
    }
    Self->Animation.ResetState();
    Self->Particles.Clear();
    RegisterCoreTuningDomains();
    for (const world::TuningDomainEntry& Entry : Self->TuningRegistry.GetEntries()) {
        Entry.ResetToDefaultsFunction();
    }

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
                PLANA_LOG_WARN(Runtime, "Optional config '{}' failed validation: {}", Entry.ConfigPath, Error);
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
            PLANA_LOG_ERROR(Runtime, "GameModule '{}' failed OnInitialize", Self->Config.GameModule->GetName());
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
        RenderConfig.EnableReadback = Self->Config.EnableFrameReadback;
        RenderConfig.TargetPlatform = &Self->PlatformLayer;
        RenderConfig.Assets = &Self->Assets;
        RenderConfig.ShaderSearchDirectory = Self->Config.ShaderSearchDirectory;

        if (CandidateRenderer->Initialize(RenderConfig)) {
            Self->RendererLayer = std::move(CandidateRenderer);
            WatchShaderSources();
        } else if (RequireGraphics) {
            PLANA_LOG_ERROR(Runtime, "Required Vulkan 1.3 Renderer failed to initialize");
            return AbortInitialize();
        } else {
            PLANA_LOG_WARN(Runtime, "Vulkan 1.3 Renderer unavailable; continuing without GPU rendering");
        }
    }

    Self->Stepper = core::FixedTimestepStepper(Self->Config.FixedTimestepSec, Self->Config.MaxTicksPerFrame);
    Self->Stepper.Reset();
    Self->Pacer = core::FramePacer(Self->Config.FixedTimestepSec);
    Self->WallTimer.Reset();
    Self->FrameTimer.Reset();
    Self->HotReloadPollTimer.Reset();
    Self->AccumulatedLookDelta = core::Vec2{0.0f, 0.0f};
    Self->Latch.Reset();
    Self->RightMouseLooking = false;

    Self->Initialized = true;

    // Load engine://config/engine.json when present.
    if (Self->Vfs.Exists("engine://config/engine.json")) {
        std::string IgnoredError;
        (void)LoadTuning("engine://config/engine.json", IgnoredError);
    }

    // Load optional initial .scene.json if provided.
    if (!Self->Config.InitialScenePath.empty()) {
        std::string SceneError;
        if (!LoadScene(Self->Config.InitialScenePath, SceneError)) {
            PLANA_LOG_ERROR(
                Runtime,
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
        Runtime,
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
    (void)Self->ActiveWorld.RemoveResource<gameplay::GamePhysics>();
    (void)Self->ActiveWorld.RemoveResource<physics::PhysicsWorld>();
    (void)Self->ActiveWorld.RemoveResource<audio::AudioEngine>();
    (void)Self->ActiveWorld.RemoveResource<particles::ParticleSimulation>();
    (void)Self->ActiveWorld.RemoveResource<world::FixedTime>();
    (void)Self->ActiveWorld.RemoveResource<world::FrameTime>();
    (void)Self->ActiveWorld.RemoveResource<gameplay::PlayerInputs>();
    (void)Self->ActiveWorld.RemoveResource<world::ActiveCamera>();
    (void)Self->ActiveWorld.RemoveResource<world::AudioClock>();
    Self->Timelines.Release(Self->Audio);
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
    (void)Self->ActiveWorld.RemoveResource<gameplay::GamePhysics>();
    (void)Self->ActiveWorld.RemoveResource<physics::PhysicsWorld>();
    (void)Self->ActiveWorld.RemoveResource<audio::AudioEngine>();
    (void)Self->ActiveWorld.RemoveResource<particles::ParticleSimulation>();
    (void)Self->ActiveWorld.RemoveResource<world::FixedTime>();
    (void)Self->ActiveWorld.RemoveResource<world::FrameTime>();
    (void)Self->ActiveWorld.RemoveResource<gameplay::PlayerInputs>();
    (void)Self->ActiveWorld.RemoveResource<world::ActiveCamera>();
    Self->Animation.ResetState();
    Self->Particles.Clear();
    (void)Self->ActiveWorld.RemoveResource<world::AudioClock>();
    Self->Timelines.Release(Self->Audio);
    Self->Audio.Shutdown();
    Self->Physics.Shutdown();
    Self->Jobs.Shutdown();
    Self->ActiveWorld.Clear();
    Self->Watcher.Clear();
    Self->ShaderWatcher.Clear();
    Self->Vfs.Shutdown();
    Self->PlatformLayer.Shutdown();
    for (auto& CallbackList : Self->StageCallbacks) {
        CallbackList.clear();
    }
    Self->BoundaryHooks.clear();
    Self->Extractor.MotionHistory.Clear();
    Self->Latch.Reset();
    Self->SimulationPaused = false;
    Self->FullReloadRequested = false;
    Self->PendingSimulationSteps = 0;
    Self->InBoundaryHook = false;
    Self->InRenderSync = false;

    Self->Initialized = false;
    PLANA_LOG_INFO(
        Runtime,
        "Shutdown complete ({} frames, {} sim ticks)",
        Self->Stats.FramesExecuted,
        Self->Stats.SimTicksExecuted
    );
}

bool Runtime::IsGraphicsActive() const noexcept {
    return Self->RendererLayer != nullptr && Self->RendererLayer->IsInitialized();
}

u64 Runtime::RegisterStageCallback(world::SystemStage Stage, StageCallback Callback) {
    const auto StageIndex = static_cast<usize>(Stage);
    PLANA_ASSERT(StageIndex < Self->StageCallbacks.size(), "Invalid world::SystemStage index");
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

void Runtime::UnregisterStageCallback(world::SystemStage Stage, u64 CallbackId) {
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

bool Runtime::RenderAndCaptureOffscreen(render::ImageRgba8& OutImage, bool WaitForAssets) {
    if (!IsGraphicsActive()) {
        return false;
    }

    Self->Animation.Step(Self->ActiveWorld, Self->Assets, Self->Jobs, 0.0f, WaitForAssets);
    render::RenderScene Scene = BuildWorldRenderScene({.WaitForAssets = WaitForAssets});
    if (WaitForAssets) {
        Scene.PostProcess.ForceInstantExposure = true;
    }
    Self->RendererLayer->SetRenderScene(std::move(Scene));
    if (!Self->InRenderSync) {
        const FrameContext CaptureContext{
            .FrameIndex = Self->Stats.FramesExecuted,
            .SimTick = Self->Stats.SimTicksExecuted,
            .FixedDeltaSec = Self->Config.FixedTimestepSec,
            .FrameDeltaSec = Self->Config.FixedTimestepSec,
            .InterpolationAlpha = 1.0,
            .RandomSeed = Self->Config.RandomSeed,
        };
        InvokeStage(world::SystemStage::RenderSync, CaptureContext);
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
        if (Self->PlatformLayer.ShouldQuit()) {
            return false;
        }
    }

    core::Timer StepWallTimer;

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
        FrameDeltaSec = Self->Config.GetDeterministicFrameSec();
    } else if (UsePacer) {
        // Vsync blocks the loop in bursts while the display shows every frame for one refresh.
        FrameDeltaSec = Self->Pacer.Advance(FrameDeltaSec);
    }

    const u64 CurrentFrame = Self->Stats.FramesExecuted;
    std::array<f64, static_cast<usize>(world::SystemStage::Count)> CurrentStageMs{};

    // 1. Input & Live Hot-Reload stage (default: poll every frame in Headless, every 100ms in Window)
    core::Timer StageTimer;
    {
        PLANA_PROFILE_SCOPE("Stage::Input");
        const u32 PollIntervalMs =
            Self->Config.HotReloadPollIntervalMs.value_or((Self->Config.Mode == RuntimeMode::Headless) ? 0u : 100u);
        if (Self->FullReloadRequested || PollIntervalMs == 0u ||
            Self->HotReloadPollTimer.ElapsedMs() >= static_cast<f64>(PollIntervalMs)) {
            Self->HotReloadPollTimer.Reset();
            const u32 Reloaded = PollHotReload() + PollShaderHotReload();
            if (Self->FullReloadRequested) {
                Self->FullReloadRequested = false;
                const bool ManifestReloaded = !Self->WatchedManifestLogicalPath.empty() &&
                    Self->Assets.ReloadManifest(Self->WatchedManifestLogicalPath);
                PLANA_LOG_INFO(
                    Runtime,
                    "Reload all: {} changed file(s) reloaded, asset manifest {}",
                    Reloaded,
                    ManifestReloaded ? "reloaded" : "unchanged or absent"
                );
            }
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

    InvokeStage(world::SystemStage::Input, Context);
    // What the frame's input callbacks (tools, tests) queued is in before the ticks.
    Self->Systems.RunFrameStartSyncPoint(Self->ActiveWorld);
    // Injected input (AI agent, tests) is never suppressed: suppression only stops what the person types and clicks
    // from reaching the game while DevTools has the input.
    const bool InputSuppressed = Self->SimulationInputSuppressed && !Context.Input.Injected;
    if (InputSuppressed) {
        Context.Input.ClearControls();
        Self->Latch.Reset();
    }

    UpdateMouseLock(Context.Input);
    const bool MouseLocked = Self->PlatformLayer.IsMouseLocked();
    Self->Latch.Accumulate(
        Context.Input,
        !InputSuppressed &&
            (MouseLocked ||
             (Self->FreeCameraEnabled &&
              (Self->Config.Mode == RuntimeMode::Headless ||
               Self->InputActions.IsContextActionDown("FreeCamera", "look", Context.Input))))
    );

    if (Self->FreeCameraEnabled && Self->InputActions.IsContextActionDown("FreeCamera", "look", Context.Input)) {
        Self->AccumulatedLookDelta += Context.Input.LookDelta;
        Self->RightMouseLooking = true;
    } else {
        Self->AccumulatedLookDelta = core::Vec2{0.0f, 0.0f};
        Self->RightMouseLooking = false;
    }

    (void)UpdateActiveCamera();
    if (!UseDeterministicDelta && Self->FreeCameraEnabled && !InputSuppressed) {
        platform::InputFrame CameraInput = Context.Input;
        if (!Self->RightMouseLooking) {
            CameraInput.LookDelta = core::Vec2{0.0f, 0.0f};
        }
        Self->AccumulatedLookDelta = core::Vec2{0.0f, 0.0f};
        ApplyFreeCameraInput(CameraInput, std::clamp(FrameDeltaSec, 0.0, 0.1));
    }
    CurrentStageMs[static_cast<usize>(world::SystemStage::Input)] += StageTimer.LapSec() * 1000.0;

    // 2. Fixed-timestep simulation pipeline. Fast forward feeds the stepper more time (more ticks at the normal
    // step; not on the deterministic clock, which keeps one tick per frame); slow motion shortens each tick's dt.
    // A replay plays its recorded tick times, so its slow motion runs fewer ticks per frame instead of shorter ones.
    const bool Replaying = Self->Replay.Active;
    const f64 FastForward = UseDeterministicDelta ? 1.0 : Replaying ? Self->PlaySpeed : std::max(1.0, Self->PlaySpeed);
    const f64 SlowMotion = std::min(1.0, Self->PlaySpeed);
    const core::FixedStepResult StepResult = Self->Stepper.Advance(FrameDeltaSec * FastForward);
    const u32 TickCount = Replaying ? GetReplayTicksThisFrame(StepResult.Ticks) : StepResult.Ticks;
    RecordDroppedSimTime(StepResult.DroppedSec);
    const bool IsTimedFrame = Self->Stats.FramesExecuted + 1u > Self->Config.TimingWarmupFrames;
    u32 TicksRun = 0;
    f64 TickGameTimeSec = 0.0;
    for (u32 TickOffset = 0; TickOffset < TickCount; ++TickOffset) {
        PLANA_PROFILE_SCOPE("Runtime::FixedTick");
        const core::Timer TickTimer;
        // A paused tick runs every system with zero dt; a requested single step runs at normal speed. A paused
        // replay runs no tick at all: its ticks are the recorded ones.
        const bool SteppingWhilePaused = Self->SimulationPaused && Self->PendingSimulationSteps > 0;
        if (Replaying && Self->SimulationPaused && !SteppingWhilePaused) {
            break;
        }
        if (SteppingWhilePaused) {
            --Self->PendingSimulationSteps;
        }
        const bool TickPaused = Self->SimulationPaused && !SteppingWhilePaused;
        f64 SimSpeed = TickPaused ? 0.0 : SlowMotion;
        f64 EffectiveSimDeltaSec = std::max(0.0, Self->Config.FixedTimestepSec * SimSpeed);
        Context.SimTick = Self->Stats.SimTicksExecuted;
        Context.Input.Tick = Context.SimTick;
        Context.Input.DeltaSec = static_cast<f32>(Self->Config.FixedTimestepSec);

        core::Vec2 TickRigLookDelta{0.0f, 0.0f};
        if (TickOffset == 0) {
            TickRigLookDelta = Self->Latch.ConsumeInto(Context.Input);
        } else {
            Context.Input.ClearKeyTransitions();
            Context.Input.ScrollDelta = 0.0f;
        }

        StageTimer.Reset();
        (void)UpdateActiveCamera();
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
        platform::ResolvedInputActions TickInput = Self->InputActions.Evaluate(ActionInput);
        InputTickLog::ClearNegativeZeros(TickInput);
        const bool ReplayCatchingUp = Replaying && IsReplayCatchingUp();
        if (Replaying) {
            ReadReplayTick(TickInput, EffectiveSimDeltaSec);
            SimSpeed = EffectiveSimDeltaSec / Self->Config.FixedTimestepSec;
        }
        RecordTickInput(TickInput, EffectiveSimDeltaSec);
        TickGameTimeSec += EffectiveSimDeltaSec;

#if !defined(NDEBUG) || defined(PLANA_ENABLE_ASSERTS)
        // Every edit path refuses an entity without the components its components require or with two that conflict;
        // this catches the C++ code (tests, engine modules) that puts entities together directly.
        if (const std::string RuleErrors = Self->ActiveWorld.RecheckComponentRules(); !RuleErrors.empty()) {
            PLANA_ASSERT(false, "entities break component rules:\n{}", RuleErrors);
        }
#endif
        // Before anything of this tick moves: the pose frames drawn between this tick and the next blend from.
        RecordRenderInterpolation();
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
                .Tick = Context.SimTick,
                .StepSec = Self->Config.FixedTimestepSec,
                .DeltaSec = EffectiveSimDeltaSec,
                .Speed = SimSpeed,
                .RealTime =
                    std::abs(SimSpeed - 1.0) < 1.0e-6 && std::abs(FastForward - 1.0) < 1.0e-6 && !ReplayCatchingUp,
                .Deterministic = UseDeterministicDelta,
            }
        );

        // Engine and game systems run from the SystemScheduler (RegisterEngineSystems); stage
        // callbacks run after each stage's systems and its end sync point; what they queue waits for the next one.
        world::SystemContext SystemContext{
            .TargetWorld = &Self->ActiveWorld,
            .Stage = world::SystemStage::Input,
        };
        (void)Self->Systems.RunStage(world::SystemStage::Input, SystemContext);
        (void)Self->Systems.RunStage(world::SystemStage::PrePhysics, SystemContext);
        InvokeStage(world::SystemStage::PrePhysics, Context);
        CurrentStageMs[static_cast<usize>(world::SystemStage::PrePhysics)] += StageTimer.LapSec() * 1000.0;
        (void)Self->Systems.RunStage(world::SystemStage::Physics, SystemContext);
        InvokeStage(world::SystemStage::Physics, Context);
        CurrentStageMs[static_cast<usize>(world::SystemStage::Physics)] += StageTimer.LapSec() * 1000.0;
        (void)Self->Systems.RunStage(world::SystemStage::TransformSync, SystemContext);
        InvokeStage(world::SystemStage::TransformSync, Context);
        CurrentStageMs[static_cast<usize>(world::SystemStage::TransformSync)] += StageTimer.LapSec() * 1000.0;
        (void)Self->Systems.RunStage(world::SystemStage::PostPhysics, SystemContext);
        InvokeStage(world::SystemStage::PostPhysics, Context);
        CurrentStageMs[static_cast<usize>(world::SystemStage::PostPhysics)] += StageTimer.LapSec() * 1000.0;
        (void)Self->Systems.RunStage(world::SystemStage::Animation, SystemContext);
        InvokeStage(world::SystemStage::Animation, Context);
        CurrentStageMs[static_cast<usize>(world::SystemStage::Animation)] += StageTimer.LapSec() * 1000.0;
        // A request no system took for a whole tick has no running consumer: drop it (World::EndRequestTick).
        for (const world::World::UntakenRequests& Untaken : Self->ActiveWorld.EndRequestTick()) {
            if (Self->ReportedUntakenRequests.insert(Untaken.TypeName).second) {
                PLANA_LOG_WARN(
                    Runtime,
                    "Dropped {} {} no system took by the end of tick {}: nothing consumes it (consumer disabled or "
                    "not registered; logged once per type)",
                    Untaken.Count,
                    Untaken.TypeName,
                    Context.SimTick
                );
            }
        }

        Context.Input.ClearKeyTransitions();
        ++Self->Stats.SimTicksExecuted;
        ++TicksRun;
        RecordTickDuration(TickTimer.ElapsedMs(), IsTimedFrame);
    }
    Self->Stats.LastFrameTicks = TicksRun;
    Self->Stats.MaxFrameTicks = std::max(Self->Stats.MaxFrameTicks, TicksRun);

    FinishReplayIfDone();

    if (TickCount == 0) {
        Self->Animation.Step(Self->ActiveWorld, Self->Assets, Self->Jobs, 0.0f, UseDeterministicDelta);
    }

    // Visual-only motion between ticks (particles) follows the frame time at the play speed; while paused only
    // single-stepped ticks move it. Transforms and the camera are drawn between the last two ticks (render
    // interpolation).
    const f64 InterpolationAlpha = Replaying ? 1.0 : ComputeInterpolationAlpha(StepResult.Alpha, UseDeterministicDelta);
    Self->ActiveWorld.SetResource(
        world::FrameTime{
            .Frame = Context.FrameIndex,
            .DeltaSec = FrameDeltaSec,
            .GameDeltaSec = Self->SimulationPaused ? TickGameTimeSec : FrameDeltaSec * FastForward * SlowMotion,
            .InterpolationAlpha = InterpolationAlpha,
        }
    );

    // Look input no tick has taken yet, for the first-person camera drawn this frame: the latched mouse, and the right
    // stick held for the elapsed part of the next tick (zero when the frame shows the latest tick).
    Self->PendingRigLook = core::Vec2{0.0f, 0.0f};
    if (InterpolationAlpha < 1.0) {
        platform::InputFrame LookInput = Context.Input;
        LookInput.LookDelta = Self->Latch.RigLookDelta;
        LookInput.DeltaSec = static_cast<f32>(Self->Config.FixedTimestepSec * InterpolationAlpha);
        LookInput.HasGamepadAnalog = LookInput.HasGamepadAnalog && LookInput.DeltaSec > 0.0f;
        Self->PendingRigLook = Self->InputActions.ResolveLookDelta(LookInput);
    }

    // 3. Render extraction & submission pipeline
    Context.SimTick = Self->Stats.SimTicksExecuted;
    Context.InterpolationAlpha = InterpolationAlpha;
    StageTimer.Reset();
    {
        PLANA_PROFILE_SCOPE("Stage::RenderSync");
        world::SystemContext FrameSystemContext{
            .TargetWorld = &Self->ActiveWorld,
            .Stage = world::SystemStage::RenderSync,
        };
        (void)Self->Systems.RunStage(world::SystemStage::RenderSync, FrameSystemContext);
        InvokeStage(world::SystemStage::RenderSync, Context);
    }
    CurrentStageMs[static_cast<usize>(world::SystemStage::RenderSync)] += StageTimer.LapSec() * 1000.0;

    {
        PLANA_PROFILE_SCOPE("Stage::Render");
        InvokeStage(world::SystemStage::Render, Context);
        if (IsGraphicsActive()) {
            if (!Self->RendererLayer->RenderFrame(false)) {
                PLANA_LOG_ERROR(Runtime, "Renderer::RenderFrame failed on frame {}", CurrentFrame);
                return false;
            }
            // The particle counts this frame read back are Inspect telemetry of the particle service.
            std::vector<particles::ParticleLiveCount> Counts;
            for (const render::RenderParticleLiveCount& Count : Self->RendererLayer->GetParticleLiveCounts()) {
                Counts.push_back(particles::ParticleLiveCount{.RenderKey = Count.Key, .LiveParticles = Count.Live});
            }
            Self->Particles.SetLiveParticleCounts(Counts);
        }
    }
    CurrentStageMs[static_cast<usize>(world::SystemStage::Render)] += StageTimer.LapSec() * 1000.0;

    const f64 FrameWallMs = StepWallTimer.ElapsedMs();
    ++Self->Stats.FramesExecuted;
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

    for (usize Index = 0; Index < CurrentStageMs.size(); ++Index) {
        RecordStageDuration(static_cast<world::SystemStage>(Index), CurrentStageMs[Index], IsTimedFrame);
    }

    PLANA_PROFILE_PLOT("FrameWallMs", FrameWallMs);
    PLANA_PROFILE_FRAME();
    return !Self->PlatformLayer.ShouldQuit();
}

core::Json Runtime::BuildTickStatsJson() const {
    return core::Json{
        {"last_frame_ticks", Self->Stats.LastFrameTicks},
        {"max_frame_ticks", Self->Stats.MaxFrameTicks},
        {"max_ticks_per_frame", Self->Config.MaxTicksPerFrame},
        {"last_tick_ms", Self->Stats.LastTickTimeMs},
        {"avg_tick_ms", Self->Stats.AverageTickTimeMs},
        {"max_tick_ms", Self->Stats.MaxTickTimeMs},
        {"timed_ticks", Self->Stats.TimedTicks},
        {"tick_budget_ms", Self->Config.FixedTimestepSec * 1000.0},
        {"dropped_sim_time_sec", Self->Stats.DroppedSimTimeSec},
        {"frames_with_dropped_sim_time", Self->Stats.FramesWithDroppedSimTime},
    };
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

core::Json Runtime::BuildCpuStageTimingsJson() const {
    core::Json CpuStagesJson = core::Json::MakeObject();
    for (usize Index = 0; Index < Self->Stats.StageTimings.size(); ++Index) {
        const auto Stage = static_cast<world::SystemStage>(Index);
        const StageTimingStats& Timing = Self->Stats.StageTimings[Index];
        CpuStagesJson[std::string(core::EnumName(Stage))] = {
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

core::Json Runtime::CapturePerformanceSnapshot(bool ResetPeaks, bool IncludeGpu) {
    core::Json CpuStagesJson = BuildCpuStageTimingsJson();

    core::Json GpuJson{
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
        {"passes", core::Json::MakeArray()},
    };

    core::Json ValidationJson{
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
        core::Json PassesArray = core::Json::MakeArray();
        for (const rhi::GpuPassTiming& Pass : Device.GetLastGpuPassTimings()) {
            PassesArray.PushBack({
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
         }},
        {"ticks", BuildTickStatsJson()},
        {"cpu_stages_ms", std::move(CpuStagesJson)},
        {"gpu", std::move(GpuJson)},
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
        Self->Stats.MaxTickTimeMs = Self->Stats.LastTickTimeMs;
        Self->Stats.MaxFrameTicks = Self->Stats.LastFrameTicks;
        for (StageTimingStats& Timing : Self->Stats.StageTimings) {
            Timing.MaxMs = Timing.LastMs;
        }
    }

    return Snapshot;
}

core::Json Runtime::Inspect() const {
    const auto InspectOne = [this](std::string_view Name) {
        core::Json Result;
        (void)InspectSubsystem(Name, Result);
        return Result;
    };
    core::Json Json{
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
             {"hot_reload_events_applied", Self->Stats.HotReloadEventsApplied},
             {"shader_hot_reloads_applied", Self->Stats.ShaderHotReloadsApplied},
             {"shader_files_watched", Self->ShaderWatcher.GetWatchedCount()},
             {"cpu_stages_ms", BuildCpuStageTimingsJson()},
             {"ticks", BuildTickStatsJson()},
         }},
        {"job_system", Self->Jobs.Inspect()},
        {"platform", Self->PlatformLayer.Inspect()},
        {"vfs", Self->Vfs.Inspect()},
        {"file_watcher", Self->Watcher.Inspect()},
        {"asset_manager", Self->Assets.Inspect()},
        {"input_actions", Self->InputActions.Inspect()},
        {"physics", Self->Physics.Inspect()},
        {"animation", Self->Animation.Inspect()},
        {"audio", InspectOne("audio")},
        {"camera_rig", Self->CameraRig.Inspect()},
        {"particles", Self->Particles.Inspect()},
        {"render_tuning", Self->RenderTuning.Inspect()},
        {"toon_look", Self->ToonTuning.Inspect()},
        {"post_process_look", Self->PostProcessTuning.Inspect()},
        {"environment_look", Self->EnvironmentTuning.Inspect()},
        {"color_lut", Self->Extractor.LookLutCache.Inspect()},
        {"engine_tuning", Self->EngineTuning.Inspect()},
        {"world", Self->ActiveWorld.Inspect()},
        {"systems", Self->Systems.Inspect()},
        {"game_module", InspectOne("game")},
    };

    if (Self->RendererLayer != nullptr) {
        Json["renderer"] = Self->RendererLayer->Inspect();
    }
    return Json;
}

void Runtime::InvokeStage(world::SystemStage Stage, const FrameContext& Context) {
    const auto StageIndex = static_cast<usize>(Stage);
    const bool WasInRenderSync = Self->InRenderSync;
    if (Stage == world::SystemStage::RenderSync) {
        Self->InRenderSync = true;
    }
    const std::vector<Impl::StageCallbackEntry> Copy = Self->StageCallbacks[StageIndex];
    for (const Impl::StageCallbackEntry& Entry : Copy) {
        if (Entry.Callback) {
            Entry.Callback(Context, Self->Jobs);
        }
    }
    Self->InRenderSync = WasInRenderSync;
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
