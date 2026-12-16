#include "plana/runtime/Runtime.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <format>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "RuntimeImpl.h"
#include "RuntimeWriteKey.h"
#include "plana/ai/Behavior.h"
#include "plana/ai/Navigation.h"
#include "plana/ai/Perception.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationEngine.h"
#include "plana/anim/AnimatorRuntimeComponent.h"
#include "plana/anim/SkinnedMeshRuntimeComponent.h"
#include "plana/asset/AssetManager.h"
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
#include "plana/gameplay/SaveGame.h"
#include "plana/gameplay/UiAction.h"
#include "plana/gameplay/UiScreen.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/render/CameraData.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/InputTickLog.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/Components.h"
#include "plana/world/DebugDrawBuffer.h"
#include "plana/world/DrawPose.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/Sound.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/Time.h"
#include "plana/world/TuningFile.h"
#include "plana/world/World.h"

namespace plana::runtime {

namespace {

// Asset loading gets a quarter of the cores, at least one and at most four (Bevy's AsyncComputeTaskPool split).
constexpr u32 CoresPerBackgroundWorker = 4u;
constexpr u32 MaxBackgroundWorkers = 4u;

[[nodiscard]] u32 HardwareThreadCount() {
    return std::max(std::thread::hardware_concurrency(), 1u);
}

[[nodiscard]] u32 BackgroundWorkerCount() {
    return std::clamp(HardwareThreadCount() / CoresPerBackgroundWorker, 1u, MaxBackgroundWorkers);
}

// RequestedWorkers (--threads) wins; otherwise the cores left after the main thread and the background workers.
[[nodiscard]] u32 FrameWorkerCount(u32 RequestedWorkers, u32 BackgroundWorkers) {
    if (RequestedWorkers > 0u) {
        return RequestedWorkers;
    }
    const u32 Cores = HardwareThreadCount();
    return Cores > BackgroundWorkers + 1u ? Cores - BackgroundWorkers - 1u : 1u;
}

}  // namespace

void Runtime::RegisterEngineComponents(world::World& TargetWorld) {
    render_extract::RenderExtractor::RegisterComponents(TargetWorld);
    // Key bindings belong to the game: game://config/input_bindings.json adds or replaces named contexts.
    TargetWorld.RegisterGameTuning<platform::InputBindingsParams>();
    TargetWorld.RegisterTuning<world::DebugDrawParams>();
    particles::ParticleSimulation::RegisterComponents(TargetWorld);
    physics::PhysicsWorld::RegisterComponents(TargetWorld);
    anim::AnimationEngine::RegisterComponents(TargetWorld);
    gameplay::CameraRigEngine::RegisterComponents(TargetWorld);
    gameplay::RegisterPlayerComponents(TargetWorld);
    gameplay::RegisterGameStateTypes(TargetWorld);
    gameplay::RegisterSaveGameTypes(TargetWorld);
    gameplay::RegisterInteractionTypes(TargetWorld);
    gameplay::RegisterUiActionTypes(TargetWorld);
    gameplay::RegisterUiScreenTypes(TargetWorld);
    gameplay::RegisterKinematicMoverTypes(TargetWorld);
    ai::RegisterNavigationTypes(TargetWorld);
    ai::RegisterPerceptionTypes(TargetWorld);
    ai::RegisterBehaviorTypes(TargetWorld);
}

Runtime::Runtime()
    : Self(std::make_unique<Impl>()) {
    RegisterEngineComponents(Self->ActiveWorld);
}

Runtime::~Runtime() {
    Shutdown();
}

bool Runtime::IsInitialized() const noexcept {
    return Self->Initialized;
}

void Runtime::SetFreeCameraEnabled(bool Enabled) noexcept {
    Self->FreeCameraEnabled = Enabled;
    if (auto* const Drawn = Self->ActiveWorld.TryGetResource<gameplay::DrawnCameraInput>()) {
        Drawn->FreeFlyMovesPerFrame = FreeFlyMovesPerFrame();
    }
}

void Runtime::SetViewerCameraEnabled(bool Enabled) noexcept {
    Self->ViewerCamera.Enabled = Enabled;
}

ViewerCameraInfo Runtime::GetViewerCameraInfo() const noexcept {
    const render_extract::ViewerCameraState& Viewer = Self->ViewerCamera;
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
    const bool RigWantsLock = Self->CameraRig.WantsMouseLock() && !Self->SimulationInputSuppressed &&
        !Self->ViewerCamera.Enabled && !IsGamePaused() && !Self->UiTakesAllInput;
    if (PlatformRef.IsMouseLocked()) {
        if (!RigWantsLock) {
            (void)PlatformRef.SetMouseLocked(false);
        }
        return;
    }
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
    Self->PlayerInputSubmitted = true;
    return true;
}

core::Result<void> Runtime::SendRequestJson(std::string_view TypeName, const core::Json& Fields) {
    if (core::Result<void> Sent = Self->ActiveWorld.SendRequestJson(TypeName, Fields); !Sent) {
        return Sent;
    }
    RecordRepeatedChange(core::Json{{"request", TypeName}, {"fields", Fields}});
    return {};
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

bool Runtime::IsGamePaused() const noexcept {
    const auto* const State = std::as_const(Self->ActiveWorld).TryGetResource<gameplay::GameStateResource>();
    return State != nullptr && State->IsPaused();
}

bool Runtime::IsTimeHeld() const noexcept {
    return Self->SimulationPaused || IsGamePaused();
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

gameplay::IGameModule* Runtime::GetGameModule() const noexcept {
    return Self->Config.GameModule;
}

bool Runtime::IsSceneGameModuleMismatched() const noexcept {
    return Self->SceneGameModuleMismatch;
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

const gameplay::CameraRigEngine& Runtime::GetCameraRigEngine() const noexcept {
    return Self->CameraRig;
}

render::Renderer* Runtime::GetRenderer() noexcept {
    return Self->RendererLayer.get();
}

const world::World* Runtime::GetUiWorld() const noexcept {
    return Self->Ui != nullptr ? &std::as_const(*Self->Ui).GetWorld() : nullptr;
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
core::Result<void> Runtime::Initialize(const RuntimeConfig& InConfig) {
    if (Self->Initialized) {
        return {};
    }

    if (InConfig.Project.FixedTickHz < MinFixedTickHz || InConfig.Project.FixedTickHz > MaxFixedTickHz) {
        const std::string Reason = std::format(
            "fixed tick rate {} Hz is outside {}..{} Hz",
            InConfig.Project.FixedTickHz,
            MinFixedTickHz,
            MaxFixedTickHz
        );
        PLANA_LOG_ERROR(Runtime, "Runtime did not start: {}", Reason);
        return core::Fail(core::ErrorCode::InvalidData, Reason);
    }

    Self->Config = InConfig;
    Self->ExtractConfig = render_extract::RenderExtractConfig{
        .DeterministicClock = InConfig.DeterministicClock && InConfig.Mode == RuntimeMode::Headless,
        .FixedTimestepSec = InConfig.GetFixedTimestepSec(),
    };
    Self->Stats = RuntimeStats{};
    Self->FrameHooks.clear();
    Self->BoundaryHooks.clear();
    Self->InBoundaryHook = false;
    Self->FreeCameraEnabled = true;
    Self->SimulationInputSuppressed = false;
    Self->SceneGameModuleMismatch = false;
    Self->WatchedSceneLogicalPath.clear();
    Self->WatchedManifestLogicalPaths.clear();
    Self->LastLoadedSceneText.clear();

    platform::VfsConfig VfsConfig{};
    VfsConfig.CustomContentRoot = Self->Config.ContentRootDirectory;
    VfsConfig.CaptureDirectory = Self->Config.CaptureDirectory;
    VfsConfig.SaveDirectory = Self->Config.SaveDirectory;
    VfsConfig.GameProjectName =
        (Self->Config.GameModule != nullptr) ? std::string(Self->Config.GameModule->GetName()) : std::string{};
    VfsConfig.GameContentRoot = Self->Config.GameContentRootDirectory;
    VfsConfig.AllowPhysicalPathFallback = Self->Config.AllowPhysicalPaths;
    InitializationRollback Rollback{};
    const auto AbortInitialize = [this, &Rollback](core::Error Failure) -> core::Result<void> {
        RollBackInitialize(Rollback);
        PLANA_LOG_ERROR(Runtime, "Runtime did not start: {}", Failure.Message);
        return core::Fail(std::move(Failure));
    };

    if (!Self->Vfs.Initialize(VfsConfig)) {
        return AbortInitialize({.Code = core::ErrorCode::Internal, .Message = "the virtual file system did not start"});
    }
    Rollback.VfsUp = true;
    Self->Watcher.Clear();
    Self->Particles.GetEffects().Clear();
    Self->Particles.GetEffects().SetFileSystem(&Self->Vfs);
    Self->Sounds.GetCues().Clear();
    Self->Sounds.GetCues().SetFileSystem(&Self->Vfs);
    Self->Animation.GetAnimationGraphs().Clear();
    Self->Animation.GetAnimationGraphs().SetFileSystem(&Self->Vfs);
    Self->ActiveWorld.GetPrefabs().Clear();
    Self->ActiveWorld.GetPrefabs().SetFileSystem(&Self->Vfs);
    Self->Behaviors.GetBehaviors().Clear();
    Self->Behaviors.GetBehaviors().SetFileSystem(&Self->Vfs);
    Self->Sequences.GetSequences().Clear();
    Self->Sequences.GetSequences().SetFileSystem(&Self->Vfs);

    const u32 BackgroundWorkers = BackgroundWorkerCount();
    Self->Jobs.Initialize(FrameWorkerCount(Self->Config.WorkerThreads, BackgroundWorkers));
    Self->BackgroundJobs.Initialize(BackgroundWorkers);
    Rollback.JobsUp = true;
    if (!Self->Assets.Initialize(Self->Vfs, Self->BackgroundJobs, {})) {
        return AbortInitialize({.Code = core::ErrorCode::Internal, .Message = "the asset manager did not start"});
    }
    Rollback.AssetsUp = true;
    for (const std::string& Manifest : Self->Config.AssetManifestPaths) {
        if (!Self->Vfs.Exists(Manifest)) {
            continue;
        }
        if (const core::Result<void> Loaded = Self->Assets.ReloadManifest(Manifest); !Loaded) {
            PLANA_LOG_ERROR(Runtime, "{}; its cooked assets do not load", Loaded.error().Message);
        }
        Self->WatchedManifestLogicalPaths.push_back(Manifest);
        if (Self->Config.EnableHotReload) {
            if (const std::string ManifestPhysics = Self->Vfs.ResolveReadPath(Manifest); !ManifestPhysics.empty()) {
                WatchForHotReload(Self->Watcher, Manifest, ManifestPhysics);
            }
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
        return AbortInitialize({.Code = core::ErrorCode::Internal, .Message = "the physics world did not start"});
    }
    Rollback.PhysicsUp = true;

    // Mixing is offline (miniaudio noDevice) in every mode, so simulation never depends on the machine. Window mode
    // also plays the mixed frames on the sound card (output ring) and lets its level pace the ticks. The clock
    // resource starts at frame 0 with the engine.
    {
        if (core::Result<void> AudioUp = Self->Audio.Initialize(audio::AudioEngineConfig{}); !AudioUp) {
            return AbortInitialize(std::move(AudioUp).error().WithContext("audio engine"));
        }
        Rollback.AudioUp = true;
        Self->ActiveWorld.SetResource(world::AudioClock{.SampleRate = Self->Audio.GetSampleRate()});
        Self->ActiveWorld.SetResource(
            world::FixedTime{
                .StepSec = Self->Config.GetFixedTimestepSec(),
                .DeltaSec = static_cast<f32>(Self->Config.GetFixedTimestepSec()),
                .Deterministic = Self->Config.DeterministicClock && (Self->Config.Mode == RuntimeMode::Headless),
            }
        );
        Self->ActiveWorld.SetResource(world::FrameTime{});
        Self->ActiveWorld.SetResource(world::ActiveCamera{});
        Self->ActiveWorld.SetResource(world::DrawnCamera{});
        Self->ActiveWorld.SetResource(gameplay::DrawnCameraInput{.FreeFlyMovesPerFrame = FreeFlyMovesPerFrame()});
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
    if (Self->Config.GameModule != nullptr) {
        gameplay::GameComponentRegistrar Components(Self->ActiveWorld);
        Self->Config.GameModule->OnRegisterComponents(Components);
    }
    for (const world::TuningSlot& Slot : Self->ActiveWorld.GetTunings()) {
        (void)Self->ActiveWorld.ReplaceTuning(Slot.Name, core::Json::MakeObject());
    }

    for (const world::TuningSlot& Slot : Self->ActiveWorld.GetTunings()) {
        const std::string ConfigPath = world::TuningConfigPath(Slot);
        if (!Self->Vfs.Exists(ConfigPath)) {
            continue;
        }
        if (const core::Result<void> Loaded =
                world::LoadTuningFile(Self->ActiveWorld, Slot.Name, Self->Vfs, ConfigPath);
            !Loaded) {
            PLANA_LOG_WARN(Runtime, "Optional config '{}' failed validation: {}", ConfigPath, Loaded.error().Message);
            continue;
        }
        if (Self->Config.EnableHotReload) {
            const std::string ConfigFilePath = Self->Vfs.ResolveReadPath(ConfigPath);
            if (!ConfigFilePath.empty()) {
                WatchForHotReload(Self->Watcher, ConfigPath, ConfigFilePath);
            }
        }
    }

    LoadPlayerSettings();

    if (core::Result<void> Registered = RegisterEngineSystems(); !Registered) {
        return AbortInitialize(std::move(Registered).error());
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

    if (core::Result<void> PlatformUp = Self->PlatformLayer.Initialize(PlatformConfig); !PlatformUp) {
        return AbortInitialize(std::move(PlatformUp).error().WithContext("platform"));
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
        RenderConfig.Files = &Self->Vfs;
        RenderConfig.ShaderSearchDirectory = Self->Config.ShaderSearchDirectory;

        const core::Result<void> RendererUp = CandidateRenderer->Initialize(RenderConfig);
        if (RendererUp) {
            Self->RendererLayer = std::move(CandidateRenderer);
            WatchShaderSources();
            render::Renderer& Target = *Self->RendererLayer;
            Self->UiVideos = std::make_unique<UiVideoPlayers>(
                Self->Audio,
                UiVideoTextures{
                    .Create =
                        [&Target](u32 Width, u32 Height) {
                            return Target.CreateUiTexture(Width, Height);
                        },
                    .Upload =
                        [&Target](u32 Texture, std::span<const u8> Pixels) {
                            return Target.UploadUiTexture(Texture, Pixels);
                        },
                    .Destroy =
                        [&Target](u32 Texture) {
                            Target.DestroyUiTexture(Texture);
                        },
                },
                [this](std::string_view VideoKey) -> core::Result<std::vector<u8>> {
                    const std::string Cooked = Self->Assets.ResolveCookedPath(VideoKey);
                    if (Cooked.empty()) {
                        return core::Fail(core::ErrorCode::NotFound, "no cooked video has this key");
                    }
                    return Self->Vfs.ReadBytes(Cooked);
                }
            );
            auto CandidateUi = std::make_unique<ui::UiWorld>(ui::UiWorldConfig{
                .ReadFile = [this](std::string_view Path) -> core::Result<std::vector<u8>> {
                    return Self->Vfs.ReadBytes(Path);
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
                .PlayVideo =
                    [this](const ui::UiVideoShow& Shown) {
                        return Self->UiVideos->Show(Shown);
                    },
                .GlyphAtlasSizePixels = ui::UiWorldConfig{}.GlyphAtlasSizePixels,
                .DefaultLanguage = Self->Config.Project.DefaultLanguage,
            });
            if (core::Result<void> Registered = ui::RegisterUi(*CandidateUi); !Registered) {
                return AbortInitialize(std::move(Registered).error().WithContext("UI registration"));
            }
            if (auto* Scale = CandidateUi->GetWorld().TryGetResource<ui::UiScale>(); Scale != nullptr) {
                Scale->ReferenceWidthPixels = static_cast<f32>(Self->Config.Project.UiReferenceWidthPixels);
                Scale->ReferenceHeightPixels = static_cast<f32>(Self->Config.Project.UiReferenceHeightPixels);
            }
            CandidateUi->SetGameWorld(&Self->ActiveWorld);
            if (const auto* Actions = std::as_const(Self->ActiveWorld).TryGetResource<gameplay::UiActionNames>();
                Actions != nullptr) {
                CandidateUi->SetActionNames(Actions->Names);
            }
            if (const core::Result<void> Styles = CandidateUi->LoadStyles(); !Styles) {
                PLANA_LOG_ERROR(Runtime, "UI styles: {}; styled nodes do not draw", Styles.error().Message);
            }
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
                        WatchForHotReload(Self->Watcher, StylePath, Physical);
                    }
                }
            }
            const ui::UiGlyphAtlasInfo Atlas = CandidateUi->GetGlyphAtlas();
            Self->GlyphAtlasTexture = Self->RendererLayer->CreateUiTexture(Atlas.WidthPixels, Atlas.HeightPixels);
            CandidateUi->SetGlyphAtlasTexture(Self->GlyphAtlasTexture);
            Self->UploadedGlyphAtlasRevision = Atlas.Revision;
            Self->Ui = std::move(CandidateUi);
        } else if (RequireGraphics) {
            return AbortInitialize(RendererUp.error().WithContext("the required Vulkan 1.3 renderer did not start"));
        } else {
            PLANA_LOG_WARN(
                Runtime,
                "Vulkan 1.3 Renderer unavailable ({}); continuing without GPU rendering",
                RendererUp.error().Message
            );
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

    if (!Self->Config.InitialScenePath.empty()) {
        if (core::Result<void> Loaded = LoadScene(Self->Config.InitialScenePath); !Loaded) {
            core::Error Failure =
                std::move(Loaded).error().WithContext(std::format("initial scene '{}'", Self->Config.InitialScenePath));
            PLANA_LOG_ERROR(Runtime, "Runtime did not start: {}", Failure.Message);
            Shutdown();
            return core::Fail(std::move(Failure));
        }
    }
    if (!Self->Config.InitialUiScreenPath.empty()) {
        if (core::Result<void> Shown = LoadUiScreen(Self->Config.InitialUiScreenPath); !Shown) {
            core::Error Failure =
                std::move(Shown).error().WithContext(std::format("UI screen '{}'", Self->Config.InitialUiScreenPath));
            PLANA_LOG_ERROR(Runtime, "Runtime did not start: {}", Failure.Message);
            Shutdown();
            return core::Fail(std::move(Failure));
        }
    }

    Self->FrameTimer.Reset();

    PLANA_LOG_INFO(
        Runtime,
        "Initialized Runtime '{}' (mode={}, graphics={}, workers={}+{} background, dt={:.4f}s, seed=0x{:X})",
        Self->Config.InstanceName,
        Self->Config.Mode == RuntimeMode::Headless ? "Headless" : "Window",
        IsGraphicsActive(),
        Self->Jobs.GetWorkerCount(),
        Self->BackgroundJobs.GetWorkerCount(),
        Self->Config.GetFixedTimestepSec(),
        Self->Config.RandomSeed
    );
    return {};
}

void Runtime::RollBackInitialize(const InitializationRollback& Rollback) {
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
    Self->Sequences.Release(Self->Audio);
    Self->Sounds.Release(Self->Audio);
    if (Rollback.AudioUp) {
        Self->Audio.Shutdown();
    }

    if (Rollback.AssetsUp) {
        Self->Assets.Shutdown();
    }
    Self->Animation.ResetState();
    (void)Self->ActiveWorld.RemoveResource<particles::ParticleInstances>();
    if (Rollback.PhysicsUp) {
        Self->Physics.Shutdown();
    }
    if (Rollback.JobsUp) {
        Self->BackgroundJobs.Shutdown();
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

    Self->Assets.Shutdown();
    Self->Ui.reset();
    Self->UiVideos.reset();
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
    (void)Self->ActiveWorld.RemoveResource<particles::ParticleInstances>();
    (void)Self->ActiveWorld.RemoveResource<world::AudioClock>();
    Self->Sequences.Release(Self->Audio);
    Self->Sounds.Release(Self->Audio);
    Self->Audio.Shutdown();
    Self->Physics.Shutdown();
    Self->BackgroundJobs.Shutdown();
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

render::RenderScene Runtime::BuildWorldRenderScene(const render_extract::RenderExtractOptions& Options) {
    Self->ActiveWorld.SyncTransforms();
    (void)UpdateActiveCamera();
    const world::FrameTime FrameShown = *Self->ActiveWorld.TryGetResource<world::FrameTime>();
    world::FrameTime CaptureTime = FrameShown;
    CaptureTime.LatestTick = Self->Stats.SimTicksExecuted;
    if (!Options.InterpolateBetweenTicks) {
        CaptureTime.InterpolationAlpha = 1.0;
    }
    Self->ActiveWorld.SetResource(CaptureTime);
    Self->Extractor.BeginCapture(Options);
    world::SystemContext ExtractContext{.TargetWorld = &Self->ActiveWorld};
    (void)RunSystemStage(world::SystemStage::Extract, ExtractContext);
    Self->ActiveWorld.SetResource(FrameShown);
    return Self->Extractor.EndCapture().value_or(render::RenderScene{});
}

bool Runtime::RenderAndCaptureOffscreen(render::ImageRgba8& OutImage, bool WaitForAssets) {
    if (!IsGraphicsActive()) {
        return false;
    }

    if (!RunAnimationWithoutTick(WaitForAssets)) {
        return false;
    }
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

const FrameHistory& Runtime::GetFrameHistory() const noexcept {
    return Self->Frames;
}

core::Json Runtime::BuildGpuTimingsJson() const {
    if (!IsGraphicsActive()) {
        return core::Json{{"graphics_active", false}};
    }
    // The last frame whose GPU timestamps came back: one or two frames behind, read without waiting for the GPU.
    const rhi::Device& Device = Self->RendererLayer->GetDevice();
    const render::RenderFrameStats& RStats = Self->RendererLayer->GetLastFrameStats();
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

core::Json Runtime::BuildSystemTimingsJson(u32 TopSystems) const {
    core::Json Systems = core::Json::MakeArray();
    for (const SystemTimingInfo& System : GetSystemsByTotalTime(TopSystems)) {
        Systems.PushBack({
            {"name", System.Name},
            {"stage", std::string(core::EnumName(System.Stage))},
            {"runs", System.Timing.RunCount},
            {"total_ms", System.Timing.TotalMs},
            {"avg_ms", System.Timing.TotalMs / static_cast<f64>(System.Timing.RunCount)},
            {"max_ms", System.Timing.MaxMs},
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
        {"slowest_recent_frame", BuildSlowestRecentFrameJson()},
        {"ticks", BuildTickStatsJson()},
        {"cpu_stages_ms", BuildCpuStageTimingsJson()},
        {"systems_ms", BuildSystemTimingsJson(Options.TopSystems)},
        {"gpu", BuildGpuTimingsJson()},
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
        core::Json Result;
        (void)InspectEngineState(Name, Result);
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
        {"game_paused", IsGamePaused()},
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
             {"sim_ticks_executed", Self->Stats.SimTicksExecuted},
             {"hot_reload_events_applied", Self->Stats.HotReloadEventsApplied},
             {"shader_hot_reloads_applied", Self->Stats.ShaderHotReloadsApplied},
             {"shader_files_watched", Self->ShaderWatcher.GetWatchedCount()},
         }},
        {"job_system", core::Json{{"frame", Self->Jobs.Inspect()}, {"background", Self->BackgroundJobs.Inspect()}}},
        {"platform", Self->PlatformLayer.Inspect()},
        {"vfs", Self->Vfs.Inspect()},
        {"file_watcher", Self->Watcher.Inspect()},
        {"asset_manager", Self->Assets.Inspect()},
        {"input", Self->InputActions.InspectLastResolved()},
        {"physics", Self->Physics.Inspect()},
        {"animation", Self->Animation.Inspect()},
        {"audio", InspectOne("audio")},
        {"camera_rig", Self->CameraRig.Inspect()},
        {"particles",
         Self->Particles.Inspect(ParticleState != nullptr ? *ParticleState : particles::ParticleInstances{})},
        {"color_lut", Self->Extractor.LookLutCache.Inspect()},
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

namespace {

struct EditKeyName {
    platform::KeyCode Key{};
    bool Control = false;
    ui::UiEditKey Edit{};
};

constexpr std::array<EditKeyName, 12> EditKeyNames = {{
    {.Key = platform::KeyCode::KeyA, .Control = true, .Edit = ui::UiEditKey::SelectAll},
    {.Key = platform::KeyCode::KeyC, .Control = true, .Edit = ui::UiEditKey::Copy},
    {.Key = platform::KeyCode::KeyX, .Control = true, .Edit = ui::UiEditKey::Cut},
    {.Key = platform::KeyCode::KeyV, .Control = true, .Edit = ui::UiEditKey::Paste},
    {.Key = platform::KeyCode::Backspace, .Edit = ui::UiEditKey::Backspace},
    {.Key = platform::KeyCode::Delete, .Edit = ui::UiEditKey::Delete},
    {.Key = platform::KeyCode::Left, .Edit = ui::UiEditKey::Left},
    {.Key = platform::KeyCode::Right, .Edit = ui::UiEditKey::Right},
    {.Key = platform::KeyCode::Home, .Edit = ui::UiEditKey::Home},
    {.Key = platform::KeyCode::End, .Edit = ui::UiEditKey::End},
    {.Key = platform::KeyCode::Enter, .Edit = ui::UiEditKey::Submit},
    {.Key = platform::KeyCode::Escape, .Edit = ui::UiEditKey::Cancel},
}};

// The UI's edit key for a text-editing key press, if it means one (Control+A/C/X/V, or the key alone).
std::optional<ui::UiEditPress> ToEditPress(const platform::TextEditKeyPress& Press) {
    for (const EditKeyName& Named : EditKeyNames) {
        if (Named.Key == Press.Key && (!Named.Control || Press.Control)) {
            return ui::UiEditPress{.Key = Named.Edit, .Extend = Press.Shift};
        }
    }
    return std::nullopt;
}

void AddTextInput(platform::Platform& Platform, ui::UiInput& Input) {
    platform::TextInputFrame Typed = Platform.TakeTextInput();
    Input.TypedText = std::move(Typed.Typed);
    Input.ComposingText = std::move(Typed.Composition);
    for (const platform::TextEditKeyPress& Press : Typed.Presses) {
        if (const std::optional<ui::UiEditPress> Edit = ToEditPress(Press); Edit.has_value()) {
            Input.EditPresses.push_back(*Edit);
            if (Edit->Key == ui::UiEditKey::Paste && Input.ClipboardText.empty()) {
                Input.ClipboardText = Platform.GetClipboardText();
            }
        }
    }
}

}  // namespace

void Runtime::HandleUiInput(platform::InputFrame& Input) {
    if (Self->Ui == nullptr || Self->RendererLayer == nullptr) {
        return;
    }
    if (Self->ViewerCamera.Enabled || (Self->SimulationInputSuppressed && !Input.Injected)) {
        (void)Self->Ui->HandleInput(ui::UiInput{});
        Self->UiTakesAllInput = false;
        Self->PlatformLayer.SetTextInput(false, {}, {});
        return;
    }
    using platform::KeyCode;
    const auto& Bindings = Self->ActiveWorld.GetTuning<platform::InputBindingsParams>();
    const auto Pressed = [&](core::StringId Action) {
        return platform::InputActionMap::WasContextActionPressed(Bindings, platform::UiInputContext, Action, Input);
    };
    ui::UiInput UiFrameInput{
        .PointerPresent = !Self->PlatformLayer.IsMouseLocked() && !Self->RendererLayer->IsViewportCompositionMode(),
        .PointerPixels = Input.PointerPosition,
        .PointerPressed = Input.WasKeyPressed(KeyCode::MouseLeft),
        .PointerDown = Input.IsKeyDown(KeyCode::MouseLeft),
        .PointerReleased = Input.WasKeyReleased(KeyCode::MouseLeft),
        .WheelSteps = Input.ScrollDelta,
        .UpPressed = Pressed(platform::UiUpAction),
        .DownPressed = Pressed(platform::UiDownAction),
        .LeftPressed = Pressed(platform::UiLeftAction),
        .RightPressed = Pressed(platform::UiRightAction),
        .ConfirmPressed = Pressed(platform::UiConfirmAction),
        .CancelPressed = Pressed(platform::UiCancelAction),
    };
    AddTextInput(Self->PlatformLayer, UiFrameInput);
    const ui::UiInputUse Used = Self->Ui->HandleInput(UiFrameInput);
    Self->PlatformLayer.SetTextInput(Used.TextEditing, Used.TextAreaMinPixels, Used.TextAreaSizePixels);
    if (Used.CopiedText.has_value()) {
        Self->PlatformLayer.SetClipboardText(*Used.CopiedText);
    }
    Self->UiTakesAllInput = Used.AllInputUsed;
    if (Used.PointerUsed) {
        Input.ConsumeKeyPress(KeyCode::MouseLeft);
    }
    if (Used.WheelUsed) {
        Input.ScrollDelta = 0.0f;
    }
    if (Used.NavigationUsed) {
        for (const core::StringId Action :
             {platform::UiUpAction,
              platform::UiDownAction,
              platform::UiLeftAction,
              platform::UiRightAction,
              platform::UiConfirmAction}) {
            platform::InputActionMap::ConsumeContextActionPress(Bindings, platform::UiInputContext, Action, Input);
        }
    }
    for (const ui::UiRequestedAction& Action : Used.Actions) {
        Self->ActiveWorld.SendRequest(
            gameplay::UiActionRequest{.Action = Action.Action, .Input = Action.Input, .Text = Action.Text}
        );
    }
    for (const core::SoundCuePath& Sound : Used.Sounds) {
        Self->ActiveWorld.SendRequest(world::SoundPlayRequest{.Cue = Sound, .Spatial = false});
    }
    if (Used.AllInputUsed) {
        Input.ClearControls();
    }
}

void Runtime::RunUiFrame(f64 DeltaSec) {
    if (Self->Ui == nullptr || Self->RendererLayer == nullptr) {
        return;
    }
    render::Renderer& Target = *Self->RendererLayer;
    const bool OnViewport = Target.IsViewportCompositionMode();
    const platform::WindowSafeArea Safe =
        OnViewport ? platform::WindowSafeArea{} : Self->PlatformLayer.GetWindowSafeArea();
    const render::CameraData& Camera = Target.GetRenderCamera();
    const ui::UiFrameOptions Options{
        .DeltaSec = DeltaSec,
        .DisplayWidthPixels = OnViewport ? Target.GetViewportWidth() : Target.GetTargetWidth(),
        .DisplayHeightPixels = OnViewport ? Target.GetViewportHeight() : Target.GetTargetHeight(),
        .SafeArea =
            ui::UiSafeArea{
                .LeftPixels = static_cast<f32>(Safe.LeftPixels),
                .TopPixels = static_cast<f32>(Safe.TopPixels),
                .RightPixels = static_cast<f32>(Safe.RightPixels),
                .BottomPixels = static_cast<f32>(Safe.BottomPixels),
            },
        .WorldView = ui::UiWorldView{
            .Present = true,
            .CameraPosition = Camera.WorldOrigin,
            .CameraRelativeViewProjection = Camera.ComputeCameraRelativeViewProj(),
        },
    };
    if (!Self->Ui->Update(Options)) {
        return;
    }
    for (const core::StringId Action : Self->UiVideos->EndFrame()) {
        Self->ActiveWorld.SendRequest(gameplay::UiActionRequest{.Action = Action});
    }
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
