// Runtime start-up (Initialize and its stages) and shut-down.

#include <format>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "RuntimeImpl.h"
#include "plana/audio/AudioPacer.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/gameplay/CameraRig.h"
#include "plana/gameplay/GameModule.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/JobPools.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/Components.h"
#include "plana/world/DrawPose.h"
#include "plana/world/TuningFile.h"
#include "plana/world/World.h"

namespace plana::runtime {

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
        PLANA_LOG_ERROR("Runtime did not start: {}", Reason);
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

    Impl::StartedServices Started{};
    const auto AbortInitialize = [this, &Started](core::Error Failure) -> core::Result<void> {
        Self->TearDown(Started);
        PLANA_LOG_ERROR("Runtime did not start: {}", Failure.Message);
        return core::Fail(std::move(Failure));
    };

    if (core::Result<void> FilesUp = Self->StartFileServices(Started); !FilesUp) {
        return AbortInitialize(std::move(FilesUp).error());
    }
    if (core::Result<void> SimulationUp = Self->StartSimulationServices(Started); !SimulationUp) {
        return AbortInitialize(std::move(SimulationUp).error());
    }
    if (core::Result<void> Prepared = Self->PrepareWorld(); !Prepared) {
        return AbortInitialize(std::move(Prepared).error());
    }

    const bool WantWindowGraphics =
        (Self->Config.Mode == RuntimeMode::Window) && (Self->Config.Graphics != GraphicsMode::Disabled);
    const bool WantHeadlessGraphics =
        (Self->Config.Mode == RuntimeMode::Headless) && (Self->Config.Graphics == GraphicsMode::Enabled);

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
    Started.PlatformUp = true;

    if (WantWindowGraphics || WantHeadlessGraphics) {
        if (core::Result<void> GraphicsUp = Self->StartGraphics(); !GraphicsUp) {
            return AbortInitialize(std::move(GraphicsUp).error());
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

    if (core::Result<void> Loaded = Self->LoadInitialContent(); !Loaded) {
        core::Error Failure = std::move(Loaded).error();
        PLANA_LOG_ERROR("Runtime did not start: {}", Failure.Message);
        Shutdown();
        return core::Fail(std::move(Failure));
    }

    Self->FrameTimer.Reset();

    PLANA_LOG_INFO(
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

core::Result<void> Runtime::Impl::StartFileServices(StartedServices& Started) {
    platform::VfsConfig VfsConfig{};
    VfsConfig.CustomContentRoot = Config.ContentRootDirectory;
    VfsConfig.CaptureDirectory = Config.CaptureDirectory;
    VfsConfig.SaveDirectory = Config.SaveDirectory;
    VfsConfig.GameProjectName =
        (Config.GameModule != nullptr) ? std::string(Config.GameModule->GetName()) : std::string{};
    VfsConfig.GameContentRoot = Config.GameContentRootDirectory;
    VfsConfig.AllowPhysicalPathFallback = Config.AllowPhysicalPaths;
    Vfs.Initialize(VfsConfig);
    Started.VfsUp = true;
    Watcher.Clear();
    Particles.GetEffects().Clear();
    Particles.GetEffects().SetFileSystem(&Vfs);
    Sounds.GetCues().Clear();
    Sounds.GetCues().SetFileSystem(&Vfs);
    Animation.GetAnimationGraphs().Clear();
    Animation.GetAnimationGraphs().SetFileSystem(&Vfs);
    Behaviors.GetBehaviors().Clear();
    Behaviors.GetBehaviors().SetFileSystem(&Vfs);
    Sequences.GetSequences().Clear();
    Sequences.GetSequences().SetFileSystem(&Vfs);

    const JobPoolSizes PoolSizes = ChooseJobPoolSizes(std::thread::hardware_concurrency(), Config.WorkerThreads);
    Jobs.Initialize(PoolSizes.FrameWorkers);
    BackgroundJobs.Initialize(PoolSizes.BackgroundWorkers);
    Started.JobsUp = true;
    if (!Assets.Initialize(Vfs, BackgroundJobs, {})) {
        return core::Fail(core::ErrorCode::Internal, "the asset manager did not start");
    }
    Started.AssetsUp = true;
    for (const std::string& Manifest : Config.AssetManifestPaths) {
        if (!Vfs.Exists(Manifest)) {
            continue;
        }
        if (const core::Result<void> Loaded = Owner.LoadAssetManifest(Manifest); !Loaded) {
            PLANA_LOG_ERROR("{}; its cooked assets do not load", Loaded.error().Message);
        }
    }
    WatchAssetSources();
    return {};
}

core::Result<void> Runtime::Impl::StartSimulationServices(StartedServices& Started) {
    const GameProjectConfig& Project = Config.Project;
    const physics::PhysicsWorldConfig PhysicsConfig{
        .Gravity = core::Vec3{0.0f, -Project.GravityMps2, 0.0f},
        .MaxBodies = Project.MaxPhysicsBodies,
        .MaxContactConstraints = Project.MaxContacts,
    };
    Physics.Initialize(Jobs, &Assets, PhysicsConfig);
    Started.PhysicsUp = true;

    if (core::Result<void> AudioUp = Audio.Initialize(audio::AudioEngineConfig{}); !AudioUp) {
        return core::Fail(std::move(AudioUp).error().WithContext("audio engine"));
    }
    Started.AudioUp = true;
    if (Config.Mode == RuntimeMode::Window && Config.EnableAudioDevice) {
        const u32 Prefill = audio::ComputeTargetBufferedFrames(Config.GetFixedTimestepSec());
        if (const core::Result<void> Device = Audio.StartDevice(Config.AudioDeviceRingFrames, Prefill); !Device) {
            PLANA_LOG_WARN("No audio output, ticks follow the OS clock: {}", Device.error().Message);
        }
    }
    return {};
}

void Runtime::Impl::LoadTuningConfigs() {
    for (const world::TuningSlot& Slot : ActiveWorld.GetTunings()) {
        if (core::Result<void> Reset = ActiveWorld.ReplaceTuning(Slot.Name, core::Json::MakeObject()); !Reset) {
            PLANA_LOG_ERROR("Tuning '{}' kept its values: {}", Slot.Name, Reset.error().Message);
        }
    }
    for (const world::TuningSlot& Slot : ActiveWorld.GetTunings()) {
        const std::string ConfigPath = world::TuningConfigPath(Slot);
        if (!Vfs.Exists(ConfigPath)) {
            continue;
        }
        if (Config.EnableHotReload) {
            const std::string ConfigFilePath = Vfs.LooseFilePath(ConfigPath);
            if (!ConfigFilePath.empty()) {
                WatchForHotReload(Watcher, ConfigPath, ConfigFilePath);
            }
        }
        if (const core::Result<void> Loaded = world::LoadTuningFile(ActiveWorld, Slot.Name, Vfs, ConfigPath); !Loaded) {
            PLANA_LOG_WARN("Optional config '{}' failed validation: {}", ConfigPath, Loaded.error().Message);
        }
    }
}

core::Result<void> Runtime::Impl::PrepareWorld() {
    world::World& Active = ActiveWorld;
    Active.Clear();
    Active.SetDeterministicSeed(Config.RandomSeed);
    Active.GetPrefabs().Clear();
    Active.GetPrefabs().SetFileSystem(&Vfs);
    Active.SetResource(world::AudioClock{.SampleRate = Audio.GetSampleRate()});
    Active.SetResource(
        world::FixedTime{
            .StepSec = Config.GetFixedTimestepSec(),
            .DeltaSec = static_cast<f32>(Config.GetFixedTimestepSec()),
            .Deterministic = Config.DeterministicClock && (Config.Mode == RuntimeMode::Headless),
        }
    );
    Active.SetResource(world::FrameTime{});
    Active.SetResource(world::ActiveCamera{});
    Active.SetResource(world::DrawnCamera{});
    Active.SetResource(gameplay::DrawnCameraInput{.FreeFlyMovesPerFrame = FreeFlyMovesPerFrame()});
    Active.SetResource(gameplay::PlayerInputs{});
    Animation.ResetState();
    if (core::Result<void> Registered = RegisterGameAndSystems(Active, Systems, Config.GameModule); !Registered) {
        return Registered;
    }
    LoadTuningConfigs();
    LoadPlayerSettings();
    return {};
}

core::Result<void> Runtime::Impl::StartGraphics() {
    auto CandidateRenderer = std::make_unique<render::Renderer>();
    render::RendererConfig RenderConfig{};
    RenderConfig.Width = PlatformLayer.GetWindowWidth();
    RenderConfig.Height = PlatformLayer.GetWindowHeight();
    RenderConfig.EnableValidation = Config.EnableGpuValidation;
    RenderConfig.EnableSwapchain = (Config.Mode == RuntimeMode::Window);
    RenderConfig.EnableVSync = Config.EnableVSync;
    RenderConfig.EnableReadback = Config.EnableFrameReadback;
    RenderConfig.TargetPlatform = &PlatformLayer;
    RenderConfig.Assets = &Assets;
    RenderConfig.Files = &Vfs;
    RenderConfig.ShaderSearchDirectory = Config.ShaderSearchDirectory;

    const core::Result<void> RendererUp = CandidateRenderer->Initialize(RenderConfig);
    if (!RendererUp) {
        if (Config.Graphics == GraphicsMode::Enabled) {
            return core::Fail(RendererUp.error().WithContext("the required Vulkan 1.3 renderer did not start"));
        }
        PLANA_LOG_WARN(
            "Vulkan 1.3 Renderer unavailable ({}); continuing without GPU rendering",
            RendererUp.error().Message
        );
        return {};
    }
    RendererLayer = std::move(CandidateRenderer);
    WatchShaderSources();
    render::Renderer& Target = *RendererLayer;
    UiVideos = std::make_unique<UiVideoPlayers>(
        Audio,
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
            const std::string Cooked = Assets.ResolveCookedPath(VideoKey);
            if (Cooked.empty()) {
                return core::Fail(core::ErrorCode::NotFound, "no cooked video has this key");
            }
            return Vfs.ReadBytes(Cooked);
        }
    );
    return StartUi();
}

core::Result<void> Runtime::Impl::StartUi() {
    auto CandidateUi = std::make_unique<ui::UiWorld>(ui::UiWorldConfig{
        .ReadFile = [this](std::string_view Path) -> core::Result<std::vector<u8>> {
            return Vfs.ReadBytes(Path);
        },
        .ResolveImage = [this](std::string_view Path) -> std::optional<ui::UiImageInfo> {
            const std::optional<render::UiImageTextureInfo> Image = RendererLayer->ResolveUiImage(Path);
            if (!Image) {
                return std::nullopt;
            }
            return ui::UiImageInfo{
                .BindlessTextureIndex = Image->BindlessTextureIndex,
                .SizePixels = core::Vec2{static_cast<f32>(Image->WidthPixels), static_cast<f32>(Image->HeightPixels)},
            };
        },
        .PlayVideo =
            [this](const ui::UiVideoShow& Shown) {
                return UiVideos->Show(Shown);
            },
        .GlyphAtlasSizePixels = ui::UiWorldConfig{}.GlyphAtlasSizePixels,
        .DefaultLanguage = Config.Project.DefaultLanguage,
    });
    if (core::Result<void> Registered = ui::RegisterUi(*CandidateUi); !Registered) {
        return core::Fail(std::move(Registered).error().WithContext("UI registration"));
    }
    if (auto* Scale = CandidateUi->GetWorld().TryGetResource<ui::UiScale>(); Scale != nullptr) {
        Scale->ReferenceWidthPixels = static_cast<f32>(Config.Project.UiReferenceWidthPixels);
        Scale->ReferenceHeightPixels = static_cast<f32>(Config.Project.UiReferenceHeightPixels);
    }
    CandidateUi->SetGameWorld(&ActiveWorld);
    if (const auto* Actions = std::as_const(ActiveWorld).TryGetResource<gameplay::UiActionNames>();
        Actions != nullptr) {
        CandidateUi->SetActionNames(Actions->Names);
    }
    if (const core::Result<void> Styles = CandidateUi->LoadStyles(); !Styles) {
        PLANA_LOG_ERROR("UI styles: {}; styled nodes do not draw", Styles.error().Message);
    }
    const std::vector<std::string> OsLanguages = PlatformLayer.GetPreferredLanguages();
    const ui::UiStartLanguage Start = ui::PickStartLanguage(
        ui::UiStartLanguageOptions{
            .Chosen = Config.UiLanguage,
            .OsLanguages = OsLanguages,
            .SupportedLanguages = Config.Project.Languages,
            .DefaultLanguage = Config.Project.DefaultLanguage,
        }
    );
    PLANA_LOG_INFO("UI language '{}' ({})", Start.Language, core::EnumName(Start.Source));
    if (const core::Result<void> Shown = CandidateUi->SetLanguage(Start.Language); !Shown) {
        PLANA_LOG_ERROR("UI language '{}': {}; texts show their keys", Start.Language, Shown.error().Message);
    }
    CandidateUi->SetPseudoLocalized(Config.UiPseudoLocalized);
    if (Config.EnableHotReload) {
        for (const std::string_view StylePath : ui::UiStyleFiles) {
            if (const std::string Physical = Vfs.LooseFilePath(StylePath); !Physical.empty()) {
                WatchForHotReload(Watcher, StylePath, Physical);
            }
        }
    }
    const ui::UiGlyphAtlasInfo Atlas = CandidateUi->GetGlyphAtlas();
    GlyphAtlasTexture = RendererLayer->CreateUiTexture(Atlas.WidthPixels, Atlas.HeightPixels);
    CandidateUi->SetGlyphAtlasTexture(GlyphAtlasTexture);
    UploadedGlyphAtlasRevision = Atlas.Revision;
    Ui = std::move(CandidateUi);
    return {};
}

core::Result<void> Runtime::Impl::LoadInitialContent() {
    if (!Config.InitialScenePath.empty()) {
        if (core::Result<void> Loaded = Owner.LoadScene(Config.InitialScenePath); !Loaded) {
            return core::Fail(
                std::move(Loaded).error().WithContext(std::format("initial scene '{}'", Config.InitialScenePath))
            );
        }
    }
    if (!Config.InitialUiScreenPath.empty()) {
        if (core::Result<void> Shown = Owner.LoadUiScreen(Config.InitialUiScreenPath); !Shown) {
            return core::Fail(
                std::move(Shown).error().WithContext(std::format("UI screen '{}'", Config.InitialUiScreenPath))
            );
        }
    }
    return {};
}

void Runtime::Impl::TearDown(const StartedServices& Started) {
    if (Started.AssetsUp) {
        Assets.Shutdown();
    }
    Ui.reset();
    UiVideos.reset();
    if (RendererLayer) {
        RendererLayer->Shutdown();
        RendererLayer.reset();
    }
    Systems.RemoveSystemsWithPrefix("");
    ActiveWorld.RemoveResource<gameplay::GamePhysics>();
    ActiveWorld.RemoveResource<physics::PhysicsWorld>();
    ActiveWorld.RemoveResource<audio::AudioEngine>();
    ActiveWorld.RemoveResource<particles::ParticleSimulation>();
    ActiveWorld.RemoveResource<world::FixedTime>();
    ActiveWorld.RemoveResource<world::FrameTime>();
    ActiveWorld.RemoveResource<gameplay::PlayerInputs>();
    ActiveWorld.RemoveResource<world::ActiveCamera>();
    Animation.ResetState();
    ActiveWorld.RemoveResource<particles::ParticleInstances>();
    ActiveWorld.RemoveResource<world::AudioClock>();
    Sequences.Release(Audio);
    Sounds.Release(Audio);
    if (Started.AudioUp) {
        Audio.Shutdown();
    }
    if (Started.PhysicsUp) {
        Physics.Shutdown();
    }
    Recooker.reset();
    if (Started.JobsUp) {
        BackgroundJobs.Shutdown();
        Jobs.Shutdown();
    }
    ActiveWorld.Clear();
    Watcher.Clear();
    ShaderWatcher.Clear();
    if (Started.VfsUp) {
        Vfs.Shutdown();
    }
    if (Started.PlatformUp) {
        PlatformLayer.Shutdown();
    }
    FrameHooks.clear();
    BoundaryHooks.clear();
    Extractor.MotionHistory.Clear();
    Latch.Reset();
    SimulationPaused = false;
    FullReloadRequested = false;
    PendingSimulationSteps = 0;
    InBoundaryHook = false;
    InRenderSync = false;
}

void Runtime::Shutdown() {
    if (!Self->Initialized) {
        return;
    }
    Self->TearDown(
        Impl::StartedServices{
            .VfsUp = true,
            .JobsUp = true,
            .AssetsUp = true,
            .PhysicsUp = true,
            .AudioUp = true,
            .PlatformUp = true,
        }
    );
    Self->Initialized = false;
    PLANA_LOG_INFO(
        "Shutdown complete ({} frames, {} sim ticks)",
        Self->Stats.FramesExecuted,
        Self->Stats.SimTicksExecuted
    );
}

}  // namespace plana::runtime
