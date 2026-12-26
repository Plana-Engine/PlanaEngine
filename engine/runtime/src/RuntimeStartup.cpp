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
#include "plana/gameplay/Multiplayer.h"
#include "plana/gameplay/SaveGame.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/platform/FileUtility.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/JobPools.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/Components.h"
#include "plana/world/DrawPose.h"
#include "plana/world/TuningFile.h"
#include "plana/world/World.h"

namespace plana::runtime {

core::Result<void> Runtime::Initialize(const RuntimeConfig& Config, gameplay::IGameModule* GameModule) {
    if (Self->Initialized) {
        return {};
    }

    if (Config.Project.FixedTickHz < MinFixedTickHz || Config.Project.FixedTickHz > MaxFixedTickHz) {
        const std::string Reason = std::format(
            "fixed tick rate {} Hz is outside {}..{} Hz",
            Config.Project.FixedTickHz,
            MinFixedTickHz,
            MaxFixedTickHz
        );
        PLANA_LOG_ERROR("Runtime did not start: {}", Reason);
        return core::Fail(core::ErrorCode::InvalidData, Reason);
    }

    Self = std::make_unique<Impl>(*this, Config, GameModule);
    RegisterEngineComponents(Self->ActiveWorld);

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
    Self->ChooseRandomSeed();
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
    if (core::Result<void> UiUp = Self->StartUi(); !UiUp) {
        return AbortInitialize(std::move(UiUp).error());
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
        "Initialized Runtime '{}' (mode={}, graphics={}, workers={}+{} background, dt={:.4f}s)",
        Self->Config.InstanceName,
        Self->Config.Mode == RuntimeMode::Headless ? "Headless" : "Window",
        IsGraphicsActive(),
        Self->Jobs.GetWorkerCount(),
        Self->BackgroundJobs.GetWorkerCount(),
        Self->Config.GetFixedTimestepSec()
    );
    return {};
}

core::Result<void> Runtime::Impl::StartFileServices(StartedServices& Started) {
    platform::VfsConfig VfsConfig{};
    VfsConfig.CustomContentRoot = Config.ContentRootDirectory;
    VfsConfig.CaptureDirectory = Config.CaptureDirectory;
    VfsConfig.SaveDirectory = Config.SaveDirectory;
    VfsConfig.GameProjectName = (GameModule != nullptr) ? std::string(GameModule->GetName()) : std::string{};
    VfsConfig.GameContentRoot = Config.GameContentRootDirectory;
    VfsConfig.AllowPhysicalPathFallback = Config.AllowPhysicalPaths;
    Vfs.Initialize(VfsConfig);
    Started.VfsUp = true;
    Watcher.Clear();
    if (Config.EnableHotReload) {
        for (const std::string_view AnyFile : {"engine://any", "game://any"}) {
            if (const std::string Path = Vfs.ResolveMountedWritePath(AnyFile); !Path.empty()) {
                Watcher.WatchFolder(platform::Utf8ToPath(Path).parent_path());
            }
        }
    }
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

    audio::AudioEngineConfig AudioConfig{};
    if (core::Result<std::vector<u8>> Filters = Vfs.ReadBytes(audio::DefaultHeadphoneFilters)) {
        AudioConfig.HeadphoneFilters = *std::move(Filters);
    } else {
        PLANA_LOG_WARN("Headphone sound is not available: {}", Filters.error().Message);
    }
    if (core::Result<void> AudioUp = Audio.Initialize(AudioConfig); !AudioUp) {
        return core::Fail(std::move(AudioUp).error().WithContext("audio engine"));
    }
    Started.AudioUp = true;
    if (const core::Result<void> Device = StartAudioDevice(); !Device) {
        PLANA_LOG_WARN("No audio output, ticks follow the OS clock: {}", Device.error().Message);
    }
    return {};
}

core::Result<void> Runtime::Impl::StartAudioDevice() {
    if (Config.Mode != RuntimeMode::Window || !Config.EnableAudioDevice || Audio.IsDeviceRunning()) {
        return {};
    }
    const u32 Prefill = audio::ComputeTargetBufferedFrames(Config.GetFixedTimestepSec());
    return Audio.StartDevice(Config.AudioDeviceRingFrames, Prefill);
}

core::Result<void> LoadTuningFiles(world::World& Target, const platform::VirtualFileSystem& Vfs) {
    std::string Problems;
    for (const world::TuningSlot& Slot : Target.GetTunings()) {
        if (core::Result<void> Reset = Target.ReplaceTuning(Slot.Name, core::Json::MakeObject()); !Reset) {
            return Reset;
        }
        const std::string Path = world::TuningFilePath(Slot);
        if (const std::string OldPath = world::OldTuningFilePath(Slot); Vfs.Exists(OldPath)) {
            Problems += std::format("{}{}: move this file to {}", Problems.empty() ? "" : "\n", OldPath, Path);
        }
        if (!Vfs.Exists(Path)) {
            continue;
        }
        if (core::Result<void> Loaded = world::LoadTuningFile(Target, Slot.Name, Vfs, Path); !Loaded) {
            Problems += std::format("{}{}: {}", Problems.empty() ? "" : "\n", Path, Loaded.error().Message);
        }
    }
    return Problems.empty() ? core::Result<void>{} : core::Fail(core::ErrorCode::InvalidData, std::move(Problems));
}

void Runtime::Impl::WatchTuningFiles() {
    if (!Config.EnableHotReload) {
        return;
    }
    for (const world::TuningSlot& Slot : ActiveWorld.GetTunings()) {
        const std::string Path = world::TuningFilePath(Slot);
        if (const std::string Physical = Vfs.LooseFilePath(Path); !Physical.empty() && Vfs.Exists(Path)) {
            WatchForHotReload(Watcher, Path, Physical);
        }
    }
}

core::Result<void> Runtime::Impl::PrepareWorld() {
    world::World& Active = ActiveWorld;
    Active.Clear();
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
    Active.SetResource(gameplay::MultiplayerResource{});
    if (core::Result<void> Registered = RegisterGameAndSystems(Active, Systems, GameModule); !Registered) {
        return Registered;
    }
    if (core::Result<void> Tunings = LoadTuningFiles(Active, Vfs); !Tunings) {
        // With hot reload on, the file can be corrected while this runs, and is then loaded.
        if (!Config.EnableHotReload) {
            return Tunings;
        }
        PLANA_LOG_ERROR("Tuning keeps its defaults until corrected: {}", Tunings.error().Message);
    }
    WatchTuningFiles();
    LoadPlayerSettings();
    const bool HasProfile = Config.Mode == RuntimeMode::Window;
    OwnPersons =
        ListLocalPersons(Config.Person ? *Config.Person : (HasProfile ? ReadOrMakePlayerProfile() : DefaultPerson));
    LocalPersons = OwnPersons;
    Active.SetResource(gameplay::SaveSlotsResource{.Slots = ListSaveSlots()});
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
    return {};
}

namespace {

constexpr u32 TextureWithoutGpu = 0;

[[nodiscard]] std::optional<ui::UiImageInfo> ReadUiImageSize(asset::AssetManager& Assets, std::string_view Path) {
    const asset::TextureLease Lease = Assets.LoadTextureSync(Path);
    const asset::TextureAssetPtr Texture = Assets.GetTexture(Lease.Get());
    if (!Texture) {
        return std::nullopt;
    }
    return ui::UiImageInfo{
        .BindlessTextureIndex = TextureWithoutGpu,
        .SizePixels = core::Vec2{static_cast<f32>(Texture->Header.Width), static_cast<f32>(Texture->Header.Height)},
    };
}

[[nodiscard]] UiVideoTextures VideoTexturesOf(render::Renderer& Target) {
    return UiVideoTextures{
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
    };
}

[[nodiscard]] UiVideoTextures VideoTexturesWithoutGpu() {
    return UiVideoTextures{
        .Create =
            [](u32, u32) {
                return TextureWithoutGpu;
            },
        .Upload =
            [](u32, std::span<const u8>) {
                return true;
            },
        .Destroy = [](u32) {},
    };
}

}  // namespace

std::optional<ui::UiImageInfo> Runtime::Impl::ResolveUiImage(std::string_view Path) {
    if (RendererLayer == nullptr) {
        return ReadUiImageSize(Assets, Path);
    }
    const std::optional<render::UiImageTextureInfo> Image = RendererLayer->ResolveUiImage(Path);
    if (!Image) {
        return std::nullopt;
    }
    return ui::UiImageInfo{
        .BindlessTextureIndex = Image->BindlessTextureIndex,
        .SizePixels = core::Vec2{static_cast<f32>(Image->WidthPixels), static_cast<f32>(Image->HeightPixels)},
    };
}

std::optional<ui::UiImageInfo> Runtime::ResolveUiImage(std::string_view Path) {
    return Self->ResolveUiImage(Path);
}

core::Result<void> Runtime::Impl::StartUi() {
    render::Renderer* const Target = RendererLayer.get();
    UiVideos = std::make_unique<UiVideoPlayers>(
        Audio,
        Target != nullptr ? VideoTexturesOf(*Target) : VideoTexturesWithoutGpu(),
        [this](std::string_view VideoKey) -> core::Result<std::vector<u8>> {
            const std::string Cooked = Assets.ResolveCookedPath(VideoKey);
            if (Cooked.empty()) {
                return core::Fail(core::ErrorCode::NotFound, "no cooked video has this key");
            }
            return Vfs.ReadBytes(Cooked);
        }
    );
    auto CandidateUi = std::make_unique<ui::UiWorld>(ui::UiWorldConfig{
        .ReadFile = [this](std::string_view Path) -> core::Result<std::vector<u8>> {
            return Vfs.ReadBytes(Path);
        },
        .ResolveImage =
            [this](std::string_view Path) {
                return ResolveUiImage(Path);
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
        PLANA_LOG_ERROR("UI styles: {}; a screen that uses a wrong style does not open", Styles.error().Message);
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
        const auto Watch = [this](std::string_view Path) {
            if (const std::string Physical = Vfs.LooseFilePath(Path); !Physical.empty()) {
                WatchForHotReload(Watcher, Path, Physical);
            }
        };
        std::ranges::for_each(ui::UiStyleFiles, Watch);
        for (const std::string& Language : Config.Project.Languages) {
            std::ranges::for_each(ui::ListStringTables(ui::UiPurpose::Runtime, Language), Watch);
        }
    }
    const ui::UiGlyphAtlasInfo Atlas = CandidateUi->GetGlyphAtlas();
    GlyphAtlasTexture =
        Target != nullptr ? Target->CreateUiTexture(Atlas.WidthPixels, Atlas.HeightPixels) : TextureWithoutGpu;
    CandidateUi->SetGlyphAtlasTexture(GlyphAtlasTexture);
    UploadedGlyphAtlasRevision = Atlas.Revision;
    Ui = std::move(CandidateUi);
    return {};
}

core::Result<void> Runtime::Impl::LoadInitialContent() {
    if (!Config.InitialScenePath.empty()) {
        if (core::Result<void> Loaded = Owner.LoadScene(Config.InitialScenePath); !Loaded) {
            if (Config.StartEmptyWithoutInitialScene) {
                NoteFileProblem(Config.InitialScenePath, Loaded.error().Message);
                PLANA_LOG_ERROR(
                    "Started with an empty world, because '{}' did not load: {}",
                    Config.InitialScenePath,
                    Loaded.error().Message
                );
                Owner.ClearWorldScene("empty");
                return {};
            }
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
    Multiplayer = {};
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
    Animation.DropSharedCaches();
    ActiveWorld.RemoveResource<particles::ParticleInstances>();
    ActiveWorld.RemoveResource<world::AudioClock>();
    Sequences.Release(Audio);
    Sounds.Release(Audio);
    WeatherPlayer.Release(Audio);
    if (Started.AudioUp) {
        Audio.Shutdown();
    }
    if (Started.PhysicsUp) {
        Physics.Shutdown();
    }
    GameRecooker.reset();
    EngineRecooker.reset();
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
