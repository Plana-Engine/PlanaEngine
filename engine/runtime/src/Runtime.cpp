#include "plana/runtime/Runtime.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <format>
#include <limits>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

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
#include "plana/gameplay/GameState.h"
#include "plana/gameplay/Interaction.h"
#include "plana/gameplay/KinematicMover.h"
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
    gameplay::RegisterGameStateTypes(TargetWorld);
    gameplay::RegisterInteractionTypes(TargetWorld);
    gameplay::RegisterKinematicMoverTypes(TargetWorld);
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

void Runtime::SetViewerCameraEnabled(bool Enabled) noexcept {
    Self->ViewerCamera.Enabled = Enabled;
}

ViewerCameraInfo Runtime::GetViewerCameraInfo() const noexcept {
    const ViewerCameraState& Viewer = Self->ViewerCamera;
    return ViewerCameraInfo{
        .Enabled = Viewer.Enabled,
        .Placed = Viewer.Placed,
        .Position = Viewer.Pose.Position,
        .Rotation = Viewer.Pose.Rotation,
    };
}

void Runtime::UpdateMouseLock(platform::InputFrame& Input) {
    platform::Platform& PlatformRef = Self->PlatformLayer;
    if (Self->Config.Mode == RuntimeMode::Headless) {
        return;
    }
    const bool RigWantsLock =
        Self->CameraRig.WantsMouseLock() && !Self->SimulationInputSuppressed && !Self->ViewerCamera.Enabled;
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

RenderQualityTuningStore& Runtime::GetRenderQualityTuning() noexcept {
    return Self->RenderQualityTuning;
}

const RenderQualityTuningStore& Runtime::GetRenderQualityTuning() const noexcept {
    return Self->RenderQualityTuning;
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

ui::UiWorld* Runtime::GetUi() noexcept {
    return Self->Ui.get();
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

    if (InConfig.Project.FixedTickHz < MinFixedTickHz || InConfig.Project.FixedTickHz > MaxFixedTickHz) {
        PLANA_LOG_ERROR(
            Runtime,
            "Fixed tick rate {} Hz is outside {}..{} Hz",
            InConfig.Project.FixedTickHz,
            MinFixedTickHz,
            MaxFixedTickHz
        );
        return false;
    }

    Self->Config = InConfig;
    Self->Stats = RuntimeStats{};
    Self->FrameHooks.clear();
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

    const GameProjectConfig& Project = Self->Config.Project;
    const physics::PhysicsWorldConfig PhysicsConfig{
        .Gravity = core::Vec3{0.0f, -Project.GravityMps2, 0.0f},
        .MaxBodies = Project.MaxPhysicsBodies,
        .MaxContactConstraints = Project.MaxContacts,
    };
    if (!Self->Physics.Initialize(Self->Jobs, &Self->Assets, PhysicsConfig)) {
        return AbortInitialize();
    }
    Rollback.PhysicsUp = true;

    // Mixing is offline (miniaudio noDevice) in every mode, so simulation never depends on the machine. Window mode
    // also plays the mixed frames on the sound card (output ring) and lets its level pace the ticks. The clock
    // resource starts at frame 0 with the engine.
    {
        if (const core::Result<void> AudioUp = Self->Audio.Initialize(audio::AudioEngineConfig{}); !AudioUp) {
            PLANA_LOG_ERROR(Runtime, "Audio engine failed to initialize: {}", AudioUp.error().Message);
            return AbortInitialize();
        }
        Rollback.AudioUp = true;
        Self->ActiveWorld.SetResource(world::AudioClock{.SampleRate = Self->Audio.GetSampleRate()});
        // Time and input exist from the start (replaced before every tick and frame), so systems always find them.
        Self->ActiveWorld.SetResource(
            world::FixedTime{
                .StepSec = Self->Config.GetFixedTimestepSec(),
                .DeltaSec = Self->Config.GetFixedTimestepSec(),
                .Deterministic = Self->Config.DeterministicClock && (Self->Config.Mode == RuntimeMode::Headless),
            }
        );
        Self->ActiveWorld.SetResource(world::FrameTime{});
        Self->ActiveWorld.SetResource(world::ActiveCamera{});
        Self->ActiveWorld.SetResource(gameplay::PlayerInputs{});
        if (Self->Config.Mode == RuntimeMode::Window && Self->Config.EnableAudioDevice) {
            const u32 Prefill = audio::ComputeTargetBufferedFrames(Self->Config.GetFixedTimestepSec());
            if (const core::Result<void> Device = Self->Audio.StartDevice(Self->Config.AudioDeviceRingFrames, Prefill);
                !Device) {
                PLANA_LOG_WARN(Runtime, "No audio output, ticks follow the OS clock: {}", Device.error().Message);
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
            if (const core::Result<void> Loaded = Entry.LoadFromFileFunction(Self->Vfs, Entry.ConfigPath); !Loaded) {
                PLANA_LOG_WARN(
                    Runtime,
                    "Optional config '{}' failed validation: {}",
                    Entry.ConfigPath,
                    Loaded.error().Message
                );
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
        gameplay::GameComponentRegistrar Components(Self->ActiveWorld);
        Self->Config.GameModule->OnRegisterComponents(Components);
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
            auto CandidateUi = std::make_unique<ui::UiWorld>(ui::UiWorldConfig{
                .ReadFile = [this](std::string_view Path) -> core::Result<std::vector<u8>> {
                    std::vector<u8> Bytes;
                    if (!Self->Vfs.ReadBytes(Path, Bytes)) {
                        return core::Fail(core::ErrorCode::NotFound, std::format("'{}' did not read", Path));
                    }
                    return Bytes;
                },
                .ResolveImage = [this](std::string_view Path) -> std::optional<ui::UiImageInfo> {
                    const std::optional<render::UiImageTextureInfo> Image = Self->RendererLayer->ResolveUiImage(Path);
                    if (!Image) {
                        return std::nullopt;
                    }
                    return ui::UiImageInfo{
                        .BindlessTextureIndex = Image->BindlessTextureIndex,
                        .SizePixels =
                            core::Vec2{static_cast<f32>(Image->WidthPixels), static_cast<f32>(Image->HeightPixels)},
                    };
                },
                .GlyphAtlasSizePixels = ui::UiWorldConfig{}.GlyphAtlasSizePixels,
                .DefaultLanguage = Self->Config.Project.DefaultLanguage,
            });
            if (const core::Result<void> Registered = ui::RegisterUi(*CandidateUi); !Registered) {
                PLANA_LOG_ERROR(Runtime, "UI registration failed: {}", Registered.error().Message);
                return AbortInitialize();
            }
            if (auto* Scale = CandidateUi->GetWorld().TryGetResource<ui::UiScale>(); Scale != nullptr) {
                Scale->ReferenceWidthPixels = static_cast<f32>(Self->Config.Project.UiReferenceWidthPixels);
                Scale->ReferenceHeightPixels = static_cast<f32>(Self->Config.Project.UiReferenceHeightPixels);
            }
            CandidateUi->SetGameWorld(&Self->ActiveWorld);
            if (const core::Result<void> Styles = CandidateUi->LoadStyles(); !Styles) {
                PLANA_LOG_ERROR(Runtime, "UI styles: {}; styled nodes do not draw", Styles.error().Message);
            }
            // Headless runs see no OS languages, so they start in the chosen or default language on every machine.
            const std::vector<std::string> OsLanguages = Self->PlatformLayer.GetPreferredLanguages();
            const ui::UiStartLanguage Start = ui::PickStartLanguage(
                ui::UiStartLanguageOptions{
                    .Chosen = Self->Config.UiLanguage,
                    .OsLanguages = OsLanguages,
                    .SupportedLanguages = Self->Config.Project.Languages,
                    .DefaultLanguage = Self->Config.Project.DefaultLanguage,
                }
            );
            PLANA_LOG_INFO(Runtime, "UI language '{}' ({})", Start.Language, core::EnumName(Start.Source));
            if (const core::Result<void> Shown = CandidateUi->SetLanguage(Start.Language); !Shown) {
                PLANA_LOG_ERROR(
                    Runtime,
                    "UI language '{}': {}; texts show their keys",
                    Start.Language,
                    Shown.error().Message
                );
            }
            CandidateUi->SetPseudoLocalized(Self->Config.UiPseudoLocalized);
            if (Self->Config.EnableHotReload) {
                for (const std::string_view StylePath : ui::UiStyleFiles) {
                    if (const std::string Physical = Self->Vfs.ResolveReadPath(StylePath); !Physical.empty()) {
                        (void)Self->Watcher.WatchFile(StylePath, Physical);
                    }
                }
            }
            const ui::UiGlyphAtlasInfo Atlas = CandidateUi->GetGlyphAtlas();
            Self->GlyphAtlasTexture = Self->RendererLayer->CreateUiTexture(Atlas.WidthPixels, Atlas.HeightPixels);
            CandidateUi->SetGlyphAtlasTexture(Self->GlyphAtlasTexture);
            Self->UploadedGlyphAtlasRevision = Atlas.Revision;
            Self->Ui = std::move(CandidateUi);
        } else if (RequireGraphics) {
            PLANA_LOG_ERROR(Runtime, "Required Vulkan 1.3 Renderer failed to initialize");
            return AbortInitialize();
        } else {
            PLANA_LOG_WARN(Runtime, "Vulkan 1.3 Renderer unavailable; continuing without GPU rendering");
        }
    }

    Self->Stepper = core::FixedTimestepStepper(Self->Config.GetFixedTimestepSec(), Self->Config.MaxTicksPerFrame);
    Self->Stepper.Reset();
    Self->Pacer = core::FramePacer(Self->Config.GetFixedTimestepSec());
    Self->WallTimer.Reset();
    Self->FrameTimer.Reset();
    Self->HotReloadPollTimer.Reset();
    Self->AccumulatedLookDelta = core::Vec2{0.0f, 0.0f};
    Self->Latch.Reset();
    Self->RightMouseLooking = false;

    Self->Initialized = true;

    // Load engine://config/engine.json when present.
    if (Self->Vfs.Exists("engine://config/engine.json")) {
        (void)LoadTuning("engine://config/engine.json");
    }

    // Load optional initial .scene.json if provided.
    if (!Self->Config.InitialScenePath.empty()) {
        if (const core::Result<void> Loaded = LoadScene(Self->Config.InitialScenePath); !Loaded) {
            PLANA_LOG_ERROR(
                Runtime,
                "Failed to load initial scene '{}': {}",
                Self->Config.InitialScenePath,
                Loaded.error().Message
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
        Self->Config.GetFixedTimestepSec(),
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
    Self->Ui.reset();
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
    Self->FrameHooks.clear();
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

u64 Runtime::RegisterFrameHook(FrameHookPoint Point, FrameHook Hook) {
    if (!Hook) {
        return 0ULL;
    }
    const u64 Id = Self->NextCallbackId++;
    Self->FrameHooks.push_back(
        Impl::FrameHookEntry{
            .Id = Id,
            .Point = Point,
            .Hook = std::move(Hook),
        }
    );
    return Id;
}

void Runtime::UnregisterFrameHook(u64 HookId) {
    if (HookId == 0ULL) {
        return;
    }
    std::erase_if(Self->FrameHooks, [HookId](const Impl::FrameHookEntry& Item) {
        return Item.Id == HookId;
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
            .FixedDeltaSec = Self->Config.GetFixedTimestepSec(),
            .FrameDeltaSec = Self->Config.GetFixedTimestepSec(),
            .InterpolationAlpha = 1.0,
            .RandomSeed = Self->Config.RandomSeed,
        };
        RunFrameHooks(FrameHookPoint::BeforeRender, CaptureContext);
        RunUiFrame(0.0);
    }
    if (!Self->RendererLayer->RenderFrame(true)) {
        return false;
    }
    return Self->RendererLayer->CaptureOffscreenImage(OutImage);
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
        {"tick_budget_ms", Self->Config.GetFixedTimestepSec() * 1000.0},
        {"dropped_sim_time_sec", Self->Stats.DroppedSimTimeSec},
        {"frames_with_dropped_sim_time", Self->Stats.FramesWithDroppedSimTime},
    };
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
    return Self->Config.GetFixedTimestepSec() * 1500.0;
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
        {"fixed_tick_hz", Self->Config.Project.FixedTickHz},
        {"fixed_timestep_sec", Self->Config.GetFixedTimestepSec()},
        {"simulation_paused", Self->SimulationPaused},
        {"play_speed", Self->PlaySpeed},
        {"viewer_camera",
         {
             {"enabled", Self->ViewerCamera.Enabled},
             {"placed", Self->ViewerCamera.Placed},
             {"position",
              core::Json::MakeArray(
                  {Self->ViewerCamera.Pose.Position.X,
                   Self->ViewerCamera.Pose.Position.Y,
                   Self->ViewerCamera.Pose.Position.Z}
              )},
         }},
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
        {"render_quality", Self->RenderQualityTuning.Inspect()},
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
    if (Self->Ui != nullptr) {
        Json["ui"] = Self->Ui->Inspect();
    }
    return Json;
}

void Runtime::RunUiFrame(f64 DeltaSec) {
    if (Self->Ui == nullptr || Self->RendererLayer == nullptr) {
        return;
    }
    render::Renderer& Target = *Self->RendererLayer;
    // The DevTools viewport is a picture inside the window: no notch reaches it.
    const bool OnViewport = Target.IsViewportCompositionMode();
    const platform::WindowSafeArea Safe =
        OnViewport ? platform::WindowSafeArea{} : Self->PlatformLayer.GetWindowSafeArea();
    const ui::UiFrameOptions Options{
        .DeltaSec = DeltaSec,
        .DisplayWidthPixels = OnViewport ? Target.GetViewportWidth() : Target.GetTargetWidth(),
        .DisplayHeightPixels = OnViewport ? Target.GetViewportHeight() : Target.GetTargetHeight(),
        .SafeArea = ui::UiSafeArea{
            .LeftPixels = static_cast<f32>(Safe.LeftPixels),
            .TopPixels = static_cast<f32>(Safe.TopPixels),
            .RightPixels = static_cast<f32>(Safe.RightPixels),
            .BottomPixels = static_cast<f32>(Safe.BottomPixels),
        },
    };
    if (!Self->Ui->Update(Options)) {
        return;
    }
    // New glyphs: the whole atlas goes up again (it changes only when text shows characters it has not drawn yet).
    if (const ui::UiGlyphAtlasInfo Atlas = Self->Ui->GetGlyphAtlas();
        Atlas.Revision != Self->UploadedGlyphAtlasRevision) {
        if (!Target.UploadUiTexture(Self->GlyphAtlasTexture, Atlas.Pixels)) {
            PLANA_LOG_WARN(Runtime, "UI glyph atlas upload failed: new glyphs draw blank this frame");
        }
        Self->UploadedGlyphAtlasRevision = Atlas.Revision;
    }
    Target.SetUiDrawList(render::UiDrawLayer::Game, Self->Ui->GetDrawList());
}

void Runtime::RunFrameHooks(FrameHookPoint Point, const FrameContext& Context) {
    const bool WasInRenderSync = Self->InRenderSync;
    if (Point == FrameHookPoint::BeforeRender) {
        Self->InRenderSync = true;
    }
    const std::vector<Impl::FrameHookEntry> Copy = Self->FrameHooks;
    for (const Impl::FrameHookEntry& Entry : Copy) {
        if (Entry.Point == Point && Entry.Hook) {
            Entry.Hook(Context);
        }
    }
    Self->InRenderSync = WasInRenderSync;
}

}  // namespace plana::runtime
