#include "plana/runtime/Runtime.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <nlohmann/json.hpp>
#include <thread>

#include "HumanoidRuntimeBridge.h"
#include "plana/core/Assert.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/rhi/Device.h"
#include "plana/world/SceneSerializer.h"

namespace plana::runtime {

namespace {

render::RenderMeshKind ToRenderMeshKind(world::PrimitiveShape Shape) noexcept {
    switch (Shape) {
        case world::PrimitiveShape::Sphere:
            return render::RenderMeshKind::Sphere;
        case world::PrimitiveShape::Plane:
            return render::RenderMeshKind::Plane;
        case world::PrimitiveShape::Box:
        default:
            return render::RenderMeshKind::Box;
    }
}

render::RenderShadingOverride ToRenderShadingOverride(world::ShadingModelOverride Override) noexcept {
    switch (Override) {
        case world::ShadingModelOverride::LitPbr:
            return render::RenderShadingOverride::LitPbr;
        case world::ShadingModelOverride::Unlit:
            return render::RenderShadingOverride::Unlit;
        case world::ShadingModelOverride::Toon:
            return render::RenderShadingOverride::Toon;
        case world::ShadingModelOverride::FromMaterial:
        default:
            return render::RenderShadingOverride::FromMaterial;
    }
}

render::ToneMapOperator ToRenderToneMapper(world::TuningToneMapper Mapper) noexcept {
    switch (Mapper) {
        case world::TuningToneMapper::Agx:
            return render::ToneMapOperator::Agx;
        case world::TuningToneMapper::Neutral:
            return render::ToneMapOperator::Neutral;
        case world::TuningToneMapper::Aces:
        default:
            return render::ToneMapOperator::Aces;
    }
}

render::AntiAliasingMode ToRenderAntiAliasing(world::TuningAntiAliasing Mode) noexcept {
    switch (Mode) {
        case world::TuningAntiAliasing::None:
            return render::AntiAliasingMode::None;
        case world::TuningAntiAliasing::Taa:
            return render::AntiAliasingMode::Taa;
        case world::TuningAntiAliasing::Fxaa:
        default:
            return render::AntiAliasingMode::Fxaa;
    }
}

}  // namespace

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

void Runtime::RegisterCoreTuningDomains() {
    TuningRegistry.Clear();

    {
        world::TuningDomainEntry EngineEntry{};
        EngineEntry.Name = "engine";
        EngineEntry.DisplayName = "Engine & PostFX";
        EngineEntry.ConfigPath = "config/engine_tuning.json";
        EngineEntry.DefaultOpenInInspector = true;
        EngineEntry.InspectFn = [this]() {
            return Tuning.Inspect();
        };
        EngineEntry.LoadFromJsonFn = [this](const nlohmann::json& Root, std::string& OutErr) {
            return Tuning.LoadFromJson(Root, OutErr);
        };
        EngineEntry.PatchFromJsonFn = [this](const nlohmann::json& Patch, std::string& OutErr) {
            return Tuning.PatchFromJson(Patch, OutErr);
        };
        EngineEntry.LoadFromFileFn =
            [this](const platform::VirtualFileSystem& VfsRef, std::string_view Path, std::string& OutErr) {
                return Tuning.LoadFromFile(VfsRef, Path, OutErr);
            };
        EngineEntry.SaveToFileFn =
            [this](platform::VirtualFileSystem& VfsRef, std::string_view Path, std::string& OutErr) {
                return Tuning.SaveToFile(VfsRef, Path, OutErr);
            };
        EngineEntry.GetRevisionFn = [this]() {
            return Tuning.GetRevision();
        };
        EngineEntry.ProfileTypeDescriptor = &world::EngineTuningParams::DescribeType();
        EngineEntry.EditProfileFn =
            [this](std::string_view /*ProfileName*/, const std::function<bool(void*)>& InspectorCb) {
                world::EngineTuningParams& Params = Tuning.GetEngineParamsMutable();
                if (InspectorCb(&Params)) {
                    Tuning.BumpRevision();
                    return true;
                }
                return false;
            };
        TuningRegistry.RegisterDomain(std::move(EngineEntry));
    }

    world::RegisterProfiledTuningDomain<physics::VehicleTuningStore, physics::VehicleTuningParams>(
        TuningRegistry,
        "vehicle",
        "Vehicle Physics Tuning",
        "config/vehicle_tuning.json",
        Physics.GetVehicleTuning()
    );
    world::RegisterProfiledTuningDomain<physics::CharacterTuningStore, physics::CharacterTuningParams>(
        TuningRegistry,
        "character",
        "Character Tuning",
        "config/character_tuning.json",
        Physics.GetCharacterTuning()
    );
    world::RegisterProfiledTuningDomain<physics::RagdollTuningStore, physics::RagdollTuningParams>(
        TuningRegistry,
        "ragdoll",
        "Ragdoll Tuning",
        "config/humanoid_ragdoll.ragdoll.json",
        Physics.GetRagdollTuning()
    );
    world::RegisterProfiledTuningDomain<CameraTuningStore, CameraTuningParams>(
        TuningRegistry,
        "camera",
        "Camera Rig Tuning",
        "config/camera_tuning.json",
        CameraRig.GetTuning()
    );

    {
        world::TuningDomainEntry AnimGraphEntry{};
        AnimGraphEntry.Name = "animgraph";
        AnimGraphEntry.DisplayName = "AnimGraph Tuning";
        AnimGraphEntry.ConfigPath = "config/humanoid_locomotion.animgraph.json";
        AnimGraphEntry.InspectFn = [this]() {
            return Anim.GetGraphStore().Inspect();
        };
        AnimGraphEntry.LoadFromJsonFn = [this](const nlohmann::json& Root, std::string& OutErr) {
            if (!Anim.GetGraphStore().LoadFromJsonString(Root.dump())) {
                OutErr = "failed loading animgraph JSON";
                return false;
            }
            return true;
        };
        AnimGraphEntry.PatchFromJsonFn = [this](const nlohmann::json& Patch, std::string& OutErr) {
            return Anim.GetGraphStore().PatchFromJson(Patch, OutErr);
        };
        AnimGraphEntry.LoadFromFileFn =
            [this](const platform::VirtualFileSystem& VfsRef, std::string_view Path, std::string& OutErr) {
                if (!Anim.GetGraphStore().LoadFromFile(VfsRef, Path)) {
                    OutErr = "failed loading animgraph";
                    return false;
                }
                return true;
            };
        AnimGraphEntry.GetRevisionFn = [this]() {
            return Anim.GetGraphStore().GetRevision();
        };
        TuningRegistry.RegisterDomain(std::move(AnimGraphEntry));
    }

    {
        world::TuningDomainEntry SurfacesEntry{};
        SurfacesEntry.Name = "surfaces";
        SurfacesEntry.DisplayName = "Physics Surfaces";
        SurfacesEntry.ConfigPath = "config/physics_surfaces.json";
        SurfacesEntry.InspectFn = [this]() {
            return Physics.GetSurfaces().Inspect();
        };
        SurfacesEntry.LoadFromJsonFn = [this](const nlohmann::json& Root, std::string& OutErr) {
            return Physics.GetSurfaces().LoadFromJson(Root, OutErr);
        };
        SurfacesEntry.PatchFromJsonFn = [this](const nlohmann::json& Patch, std::string& OutErr) {
            return Physics.GetSurfaces().PatchFromJson(Patch, OutErr);
        };
        SurfacesEntry.LoadFromFileFn =
            [this](const platform::VirtualFileSystem& VfsRef, std::string_view Path, std::string& OutErr) {
                return Physics.GetSurfaces().LoadFromFile(VfsRef, Path, OutErr);
            };
        SurfacesEntry.SaveToFileFn =
            [this](platform::VirtualFileSystem& VfsRef, std::string_view Path, std::string& OutErr) {
                return Physics.GetSurfaces().SaveToFile(VfsRef, Path, OutErr);
            };
        SurfacesEntry.GetRevisionFn = [this]() {
            return Physics.GetSurfaces().GetRevision();
        };
        TuningRegistry.RegisterDomain(std::move(SurfacesEntry));
    }

    {
        world::TuningDomainEntry InputEntry{};
        InputEntry.Name = "input";
        InputEntry.DisplayName = "Input Bindings";
        InputEntry.ConfigPath = "config/input_bindings.json";
        InputEntry.InspectFn = [this]() {
            return InputActions.Inspect();
        };
        InputEntry.LoadFromJsonFn = [this](const nlohmann::json& Root, std::string& OutErr) {
            return InputActions.LoadFromJson(Root, OutErr);
        };
        InputEntry.PatchFromJsonFn = [this](const nlohmann::json& Patch, std::string& OutErr) {
            return InputActions.PatchFromJson(Patch, OutErr);
        };
        InputEntry.LoadFromFileFn =
            [this](const platform::VirtualFileSystem& VfsRef, std::string_view Path, std::string& OutErr) {
                return InputActions.LoadFromFile(VfsRef, Path, OutErr);
            };
        InputEntry.SaveToFileFn =
            [this](platform::VirtualFileSystem& VfsRef, std::string_view Path, std::string& OutErr) {
                return InputActions.SaveToFile(VfsRef, Path, OutErr);
            };
        InputEntry.GetRevisionFn = [this]() {
            return InputActions.GetRevision();
        };
        TuningRegistry.RegisterDomain(std::move(InputEntry));
    }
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
    WatchedSceneLogicalPath.clear();
    WatchedTuningLogicalPath.clear();
    WatchedManifestLogicalPath.clear();
    LastLoadedSceneText.clear();

    const usize ArenaBytes = std::max<usize>(Config.FrameArenaBytes, 4096);
    FrameAllocator = std::make_unique<core::LinearAllocator>(ArenaBytes);

    platform::VfsConfig VfsCfg{};
    VfsCfg.CustomContentRoot = Config.ContentRootDir;
    VfsCfg.AllowPhysicalPathFallback = true;
    if (!Vfs.Initialize(VfsCfg)) {
        FrameAllocator.reset();
        return false;
    }
    Watcher.Clear();

    Jobs.Initialize(Config.WorkerThreads);
    if (!Assets.Initialize(Vfs, Jobs, Config.AssetManifestPath)) {
        Jobs.Shutdown();
        Vfs.Shutdown();
        FrameAllocator.reset();
        return false;
    }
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
        Assets.Shutdown();
        Jobs.Shutdown();
        Vfs.Shutdown();
        FrameAllocator.reset();
        return false;
    }
    Anim.ResetState();
    Anim.GetGraphStore() = anim::AnimGraphStore{};
    Physics.GetRagdollTuning().ResetDefaults();
    InputActions.ResetDefaults();
    CameraRig.GetTuning().ResetDefaults();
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
            Physics.Shutdown();
            Assets.Shutdown();
            Jobs.Shutdown();
            Vfs.Shutdown();
            FrameAllocator.reset();
            return false;
        }
    }

    // Load any game-module tuning domains registered during GameModule::OnInitialize.
    LoadRegisteredDomainsFrom(CoreDomainCount);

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
        Assets.Shutdown();
        Jobs.Shutdown();
        Vfs.Shutdown();
        FrameAllocator.reset();
        return false;
    }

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
            PlatformLayer.Shutdown();
            Assets.Shutdown();
            Jobs.Shutdown();
            Vfs.Shutdown();
            FrameAllocator.reset();
            return false;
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
    LatchedRigLookDelta = core::Vec2{0.0f, 0.0f};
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
    LatchedRigLookDelta = core::Vec2{0.0f, 0.0f};
    LatchedPressedMask = 0;
    LatchedReleasedMask = 0;
    LatchedKeysPressedMask = {};
    LatchedKeysReleasedMask = {};
    LatchedScrollDelta = 0.0f;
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

bool Runtime::LoadScene(std::string_view LogicalOrPhysicalPath, std::string& OutError) {
    if (!world::SceneSerializer::LoadSceneFile(ActiveWorld, Vfs, LogicalOrPhysicalPath, OutError)) {
        return false;
    }

    Physics.ResetSimulationState();
    Anim.ResetState();
    InputActions.SetActiveContext("Default");
    SetSceneMode(render::DemoSceneKind::WorldScene);
    PrevObjectTransforms.clear();
    PrevEntityBonePalettes.clear();
    PrevEntityMorphWeights.clear();
    LatchedPressedMask = 0;
    LatchedReleasedMask = 0;
    LatchedKeysPressedMask = {};
    LatchedKeysReleasedMask = {};
    LatchedScrollDelta = 0.0f;
    LatchedRigLookDelta = core::Vec2{0.0f, 0.0f};
    Stepper.Reset();
    if (!WatchedSceneLogicalPath.empty() && WatchedSceneLogicalPath != LogicalOrPhysicalPath) {
        Watcher.UnwatchFile(WatchedSceneLogicalPath);
    }
    WatchedSceneLogicalPath = std::string(LogicalOrPhysicalPath);
    (void)Vfs.ReadText(LogicalOrPhysicalPath, LastLoadedSceneText);
    if (Config.EnableHotReload) {
        const std::string Physical = Vfs.ResolveReadPath(LogicalOrPhysicalPath);
        if (!Physical.empty()) {
            (void)Watcher.WatchFile(WatchedSceneLogicalPath, Physical);
        }
    }
    if (Config.GameModule != nullptr) {
        gameplay::GameModuleContext GameCtx = MakeGameContext();
        Config.GameModule->OnSceneLoaded(GameCtx);
    }
    return true;
}

bool Runtime::SaveScene(std::string_view LogicalOrPhysicalPath, std::string& OutError) {
    if (!world::SceneSerializer::SaveSceneFile(ActiveWorld, Vfs, LogicalOrPhysicalPath, OutError)) {
        return false;
    }

    const bool MatchesWatched = !WatchedSceneLogicalPath.empty() &&
        (WatchedSceneLogicalPath == LogicalOrPhysicalPath ||
         Vfs.ResolveWritePath(WatchedSceneLogicalPath) == Vfs.ResolveWritePath(LogicalOrPhysicalPath));
    if (Config.EnableHotReload && MatchesWatched) {
        (void)Vfs.ReadText(LogicalOrPhysicalPath, LastLoadedSceneText);
        const std::string Physical = Vfs.ResolveReadPath(LogicalOrPhysicalPath);
        if (!Physical.empty()) {
            (void)Watcher.WatchFile(WatchedSceneLogicalPath, Physical);
        }
    }
    return true;
}

void Runtime::ClearWorldScene(std::string_view NewSceneName) {
    if (!WatchedSceneLogicalPath.empty()) {
        Watcher.UnwatchFile(WatchedSceneLogicalPath);
        WatchedSceneLogicalPath.clear();
    }
    LastLoadedSceneText.clear();
    PrevObjectTransforms.clear();
    PrevEntityBonePalettes.clear();
    PrevEntityMorphWeights.clear();
    LatchedPressedMask = 0;
    LatchedReleasedMask = 0;
    LatchedKeysPressedMask = {};
    LatchedKeysReleasedMask = {};
    LatchedScrollDelta = 0.0f;
    LatchedRigLookDelta = core::Vec2{0.0f, 0.0f};
    Stepper.Reset();
    ActiveWorld.Clear();
    Physics.ResetSimulationState();
    Anim.ResetState();
    InputActions.SetActiveContext("Default");
    ActiveWorld.SetSceneName(NewSceneName);
    SetSceneMode(render::DemoSceneKind::WorldScene);
}

bool Runtime::LoadTuning(std::string_view LogicalOrPhysicalPath, std::string& OutError) {
    if (!Tuning.LoadFromFile(Vfs, LogicalOrPhysicalPath, OutError)) {
        return false;
    }

    if (!WatchedTuningLogicalPath.empty() && WatchedTuningLogicalPath != LogicalOrPhysicalPath) {
        Watcher.UnwatchFile(WatchedTuningLogicalPath);
    }
    WatchedTuningLogicalPath = std::string(LogicalOrPhysicalPath);
    if (Config.EnableHotReload) {
        const std::string Physical = Vfs.ResolveReadPath(LogicalOrPhysicalPath);
        if (!Physical.empty()) {
            (void)Watcher.WatchFile(WatchedTuningLogicalPath, Physical);
        }
    }
    return true;
}

bool Runtime::SaveTuning(std::string_view LogicalOrPhysicalPath, std::string& OutError) {
    if (!Tuning.SaveToFile(Vfs, LogicalOrPhysicalPath, OutError)) {
        return false;
    }
    const bool MatchesWatched = !WatchedTuningLogicalPath.empty() &&
        (WatchedTuningLogicalPath == LogicalOrPhysicalPath ||
         Vfs.ResolveWritePath(WatchedTuningLogicalPath) == Vfs.ResolveWritePath(LogicalOrPhysicalPath));
    if (Config.EnableHotReload && MatchesWatched) {
        const std::string Physical = Vfs.ResolveReadPath(LogicalOrPhysicalPath);
        if (!Physical.empty()) {
            (void)Watcher.WatchFile(WatchedTuningLogicalPath, Physical);
        }
    }
    return true;
}

u32 Runtime::PollHotReload() {
    if (!Config.EnableHotReload) {
        return 0;
    }

    const bool ForceHash = (Config.Mode == RuntimeMode::Headless);
    const std::vector<platform::WatchedFileEvent> Events = Watcher.PollChanges(ForceHash);
    u32 Reloaded = 0;
    for (const platform::WatchedFileEvent& Event : Events) {
        const nlohmann::json Parsed = nlohmann::json::parse(Event.Content, nullptr, false, true);
        if (Parsed.is_discarded()) {
            PLANA_LOG_WARN("HotReload", "Ignored malformed JSON in '{}'", Event.LogicalPath);
            continue;
        }

        std::string Error;
        if (!WatchedSceneLogicalPath.empty() && Event.LogicalPath == WatchedSceneLogicalPath) {
            nlohmann::json PrevSceneJson;
            const nlohmann::json* PrevPtr = nullptr;
            if (!LastLoadedSceneText.empty()) {
                PrevSceneJson = nlohmann::json::parse(LastLoadedSceneText, nullptr, false, true);
                if (!PrevSceneJson.is_discarded()) {
                    PrevPtr = &PrevSceneJson;
                }
            }

            if (world::SceneSerializer::HotReloadFromJson(ActiveWorld, Parsed, Error, PrevPtr)) {
                LastLoadedSceneText = Event.Content;
                ++Reloaded;
                ++Stats.HotReloadEventsApplied;
                PLANA_LOG_INFO("HotReload", "Live-reloaded scene '{}' (rev={})", Event.LogicalPath, Event.Revision);
            } else {
                PLANA_LOG_WARN("HotReload", "Scene reload validation failed for '{}': {}", Event.LogicalPath, Error);
            }
        } else if (!WatchedTuningLogicalPath.empty() && Event.LogicalPath == WatchedTuningLogicalPath) {
            if (Tuning.LoadFromJson(Parsed, Error)) {
                ++Reloaded;
                ++Stats.HotReloadEventsApplied;
                PLANA_LOG_INFO("HotReload", "Live-reloaded tuning '{}' (rev={})", Event.LogicalPath, Event.Revision);
            } else {
                PLANA_LOG_WARN("HotReload", "Tuning reload validation failed for '{}': {}", Event.LogicalPath, Error);
            }
        } else if (!WatchedManifestLogicalPath.empty() && Event.LogicalPath == WatchedManifestLogicalPath) {
            if (Assets.ReloadManifest(WatchedManifestLogicalPath)) {
                ++Reloaded;
                ++Stats.HotReloadEventsApplied;
                PLANA_LOG_INFO("HotReload", "Live-reloaded cooked asset manifest '{}'", Event.LogicalPath);
            }
        } else if (
            const world::TuningDomainEntry* Domain = TuningRegistry.FindByConfigPath(Event.LogicalPath);
            Domain != nullptr && Domain->LoadFromJsonFn
        ) {
            if (Domain->LoadFromJsonFn(Parsed, Error)) {
                ++Reloaded;
                ++Stats.HotReloadEventsApplied;
                PLANA_LOG_INFO("HotReload", "Live-reloaded '{}' tuning '{}'", Domain->Name, Event.LogicalPath);
            } else {
                PLANA_LOG_WARN("HotReload", "Tuning '{}' reload failed: {}", Domain->Name, Error);
            }
        }
    }
    return Reloaded;
}

render::RenderScene Runtime::BuildWorldRenderScene(bool AgeDebugPrimitives, bool WaitForAssets) {
    PLANA_PROFILE_SCOPE("Runtime::BuildWorldRenderScene");
    ActiveWorld.SyncTransforms();

    const world::EngineTuningParams& EngineParams = Tuning.GetEngineParams();

    render::RenderScene Scene{};
    Scene.FrameIndex = Stats.FramesExecuted;
    Scene.SimTick = Stats.SimTicksExecuted;
    Scene.DeltaSeconds = static_cast<f32>(Config.FixedTimestepSeconds);
    Scene.UsePbrPipeline = EngineParams.EnablePbrPipeline;
    Scene.Environment.IblIntensity = EngineParams.AmbientIntensity;
    Scene.PostProcess.ToneMapper = ToRenderToneMapper(EngineParams.ToneMapper);
    Scene.PostProcess.AntiAliasing = ToRenderAntiAliasing(EngineParams.AntiAliasing);
    Scene.PostProcess.AutoExposureEnabled = EngineParams.AutoExposureEnabled;
    Scene.PostProcess.ManualExposureEv = EngineParams.ManualExposureEv;
    Scene.PostProcess.AdaptationSpeed = EngineParams.ExposureAdaptationSpeed;
    Scene.PostProcess.GpuCullingEnabled = EngineParams.GpuCullingEnabled;
    Scene.PostProcess.DebugViewMode = static_cast<u32>(EngineParams.RenderDebugView);

    if (RendererLayer != nullptr && RendererLayer->GetViewportHeight() > 0) {
        Scene.Camera.AspectRatio =
            static_cast<f32>(RendererLayer->GetViewportWidth()) / static_cast<f32>(RendererLayer->GetViewportHeight());
    } else if (PlatformLayer.GetWindowHeight() > 0) {
        Scene.Camera.AspectRatio =
            static_cast<f32>(PlatformLayer.GetWindowWidth()) / static_cast<f32>(PlatformLayer.GetWindowHeight());
    }

    bool FoundPrimaryCamera = false;
    bool FoundAnyCamera = false;
    ActiveWorld.EachDeterministic<world::TransformComponent, world::CameraComponent>(
        [&](world::EntityId /*Entity*/, const world::TransformComponent& Trans, const world::CameraComponent& Cam) {
            if (FoundPrimaryCamera) {
                return;
            }
            if (Cam.Primary || !FoundAnyCamera) {
                Scene.Camera.WorldOrigin = Trans.Position;
                Scene.Camera.Forward = Trans.GetForward();
                Scene.Camera.Up = Trans.GetUp();
                Scene.Camera.FovYRadians = glm::radians(std::clamp(Cam.FovYDegrees, 5.0f, 150.0f));
                Scene.Camera.NearPlane = std::max(0.01f, Cam.NearPlane);
                Scene.Camera.FarPlane = std::max(Scene.Camera.NearPlane + 1.0f, Cam.FarPlane);
                FoundAnyCamera = true;
                if (Cam.Primary) {
                    FoundPrimaryCamera = true;
                }
            }
        }
    );

    bool FoundSun = false;
    ActiveWorld.EachDeterministic<world::DirectionalLightComponent>([&](world::EntityId /*Entity*/,
                                                                        const world::DirectionalLightComponent& Light) {
        if (!FoundSun && glm::dot(Light.SunDirection, Light.SunDirection) > 1e-8f) {
            Scene.SunDirection = glm::normalize(Light.SunDirection);
            Scene.Environment.SunColor = Light.Color;
            Scene.Environment.SunIntensity = Light.Intensity;
            FoundSun = true;
        }
    });

    bool FoundEnvironment = false;
    ActiveWorld.EachDeterministic<world::EnvironmentComponent>([&](world::EntityId /*Entity*/,
                                                                   const world::EnvironmentComponent& Env) {
        if (!FoundEnvironment) {
            Scene.Environment.SkyZenithColor = Env.SkyZenithColor;
            Scene.Environment.SkyHorizonColor = Env.SkyHorizonColor;
            Scene.Environment.GroundColor = Env.GroundColor;
            Scene.Environment.IblIntensity = Env.IblIntensity * EngineParams.AmbientIntensity;
            Scene.Environment.ShadowMaxDistance = Env.ShadowMaxDistance;
            Scene.Environment.ShadowNormalBias = Env.ShadowNormalBias;
            Scene.Environment.ShadowCascadeCount = Env.ShadowCascadeCount;
            Scene.Environment.ShadowMapResolution = Env.ShadowMapResolution;
            Scene.UsePbrPipeline = true;
            FoundEnvironment = true;
        }
    });

    std::unordered_map<u64, CachedObjectTransform> NextObjectTransforms;
    NextObjectTransforms.reserve(PrevObjectTransforms.size() + 16u);
    const auto PopulatePrevTransform = [&](render::RenderObject& Obj, u32 SubNodeIndex) {
        const u64 Key = (Obj.EntityId * 1315423911ULL) ^ static_cast<u64>(SubNodeIndex + 1u);
        if (const auto Found = PrevObjectTransforms.find(Key); Found != PrevObjectTransforms.end()) {
            Obj.PrevWorldPosition = Found->second.Position;
            Obj.PrevRotation = Found->second.Rotation;
            Obj.PrevScale = Found->second.Scale;
            Obj.HasPrevTransform = true;
        }
        NextObjectTransforms[Key] = CachedObjectTransform{
            .Position = Obj.WorldPosition,
            .Rotation = Obj.Rotation,
            .Scale = Obj.Scale,
        };
    };

    ActiveWorld.EachDeterministic<world::TransformComponent, world::ProceduralMeshComponent>(
        [&](world::EntityId Entity,
            const world::TransformComponent& Trans,
            const world::ProceduralMeshComponent& Mesh) {
            if (!Mesh.Visible) {
                return;
            }

            render::RenderObject Obj{};
            Obj.EntityId = Entity.Pack64();
            Obj.MeshKind = ToRenderMeshKind(Mesh.Shape);
            Obj.WorldPosition = Trans.Position;
            Obj.Rotation = Trans.Rotation;
            Obj.Scale = Trans.Scale;
            Obj.TintColor = Mesh.TintColor;
            Obj.UvScale = Mesh.UvScale;
            Obj.UseBindlessChecker = Mesh.UseCheckerTexture;
            PopulatePrevTransform(Obj, 0u);
            Scene.Objects.push_back(std::move(Obj));

            if (Mesh.WireframeDebug) {
                world::DebugDrawBuffer TempWire;
                TempWire.AddWireBox(
                    Trans.Position,
                    Trans.Scale * 0.5f,
                    Trans.Rotation,
                    core::Vec4{1.0f, 0.90f, 0.20f, 1.0f},
                    true,
                    1
                );
                for (const world::DebugLineCommand& Cmd : TempWire.GetLines()) {
                    Scene.DebugLines.push_back(
                        render::DebugLineSegment{
                            .CameraRelativeStart = Cmd.Start.ToCameraRelative(Scene.Camera.WorldOrigin),
                            .CameraRelativeEnd = Cmd.End.ToCameraRelative(Scene.Camera.WorldOrigin),
                            .Color = Cmd.Color,
                            .DepthTest = Cmd.DepthTest,
                        }
                    );
                }
            }
        }
    );

    ActiveWorld.EachDeterministic<world::TransformComponent, world::StaticMeshComponent>(
        [&](world::EntityId Entity, const world::TransformComponent& Trans, const world::StaticMeshComponent& Mesh) {
            if (!Mesh.Visible || Mesh.MeshAssetPath.empty()) {
                return;
            }
            Scene.UsePbrPipeline = true;

            const asset::CookedModelEntry* Prefab = Assets.FindModelPrefab(Mesh.MeshAssetPath);
            if (Prefab != nullptr && !Prefab->Nodes.empty()) {
                u32 SubNodeIdx = 1u;
                for (const asset::CookedModelNodeDesc& Node : Prefab->Nodes) {
                    if (Node.MeshLogicalPath.empty()) {
                        ++SubNodeIdx;
                        continue;
                    }
                    render::RenderObject Obj{};
                    Obj.EntityId = Entity.Pack64();
                    Obj.CookedMeshPath = Node.MeshLogicalPath;
                    Obj.MaterialOverridePath = Mesh.MaterialOverridePath;
                    Obj.WorldPosition = Trans.Position;
                    Obj.Rotation = Trans.Rotation;
                    Obj.Scale = Trans.Scale;
                    Obj.HasLocalMatrix = true;
                    Obj.LocalMatrix = Node.LocalToModel;
                    Obj.TintColor = Mesh.TintColor;
                    Obj.UvScale = Mesh.UvScale;
                    Obj.CastShadows = Mesh.CastShadows;
                    Obj.WaitForAssetLoad = WaitForAssets;
                    Obj.LodBias = EngineParams.MeshLodBias;
                    Obj.ForcedLodLevel = EngineParams.ForceMeshLod;
                    Obj.ShadingOverride = ToRenderShadingOverride(Mesh.ShadingOverride);
                    PopulatePrevTransform(Obj, SubNodeIdx++);
                    Scene.Objects.push_back(std::move(Obj));
                }
                return;
            }

            render::RenderObject Obj{};
            Obj.EntityId = Entity.Pack64();
            Obj.CookedMeshPath = Mesh.MeshAssetPath;
            Obj.MaterialOverridePath = Mesh.MaterialOverridePath;
            Obj.WorldPosition = Trans.Position;
            Obj.Rotation = Trans.Rotation;
            Obj.Scale = Trans.Scale;
            Obj.TintColor = Mesh.TintColor;
            Obj.UvScale = Mesh.UvScale;
            Obj.CastShadows = Mesh.CastShadows;
            Obj.WaitForAssetLoad = WaitForAssets;
            Obj.LodBias = EngineParams.MeshLodBias;
            Obj.ForcedLodLevel = EngineParams.ForceMeshLod;
            Obj.ShadingOverride = ToRenderShadingOverride(Mesh.ShadingOverride);
            PopulatePrevTransform(Obj, 0u);
            Scene.Objects.push_back(std::move(Obj));
        }
    );

    struct SharedBonePaletteSlice {
        bool HasPalette = false;
        u32 Offset = 0;
        u32 PrevOffset = 0;
        u32 Count = 0;
    };
    std::unordered_map<u64, SharedBonePaletteSlice> SharedPalettesByOwner;
    std::unordered_map<u64, std::vector<core::Mat4>> NextEntityBonePalettes;
    std::unordered_map<u64, std::vector<anim::ActiveMorphWeightEntry>> NextEntityMorphWeights;

    const auto AcquireSharedPalette = [&](world::EntityId OwnerEnt) -> SharedBonePaletteSlice {
        const u64 OwnerKey = OwnerEnt.Pack64();
        if (const auto Found = SharedPalettesByOwner.find(OwnerKey); Found != SharedPalettesByOwner.end()) {
            return Found->second;
        }
        SharedBonePaletteSlice Slice{};
        const auto Palette = Anim.FindSkinningPalette(OwnerEnt);
        if (!Palette.empty()) {
            Slice.HasPalette = true;
            Slice.Offset = static_cast<u32>(Scene.BoneMatrices.size());
            Slice.Count = static_cast<u32>(Palette.size());
            Scene.BoneMatrices.insert(Scene.BoneMatrices.end(), Palette.begin(), Palette.end());

            Slice.PrevOffset = static_cast<u32>(Scene.PrevBoneMatrices.size());
            const auto PrevIt = PrevEntityBonePalettes.find(OwnerKey);
            if (PrevIt != PrevEntityBonePalettes.end() && PrevIt->second.size() == Palette.size()) {
                Scene.PrevBoneMatrices
                    .insert(Scene.PrevBoneMatrices.end(), PrevIt->second.begin(), PrevIt->second.end());
            } else {
                Scene.PrevBoneMatrices.insert(Scene.PrevBoneMatrices.end(), Palette.begin(), Palette.end());
            }
            if (AgeDebugPrimitives) {
                NextEntityBonePalettes.emplace(OwnerKey, std::vector<core::Mat4>(Palette.begin(), Palette.end()));
            }
        }
        SharedPalettesByOwner.emplace(OwnerKey, Slice);
        return Slice;
    };

    ActiveWorld.EachDeterministic<world::TransformComponent, anim::SkeletalMeshComponent>(
        [&](world::EntityId Entity,
            const world::TransformComponent& Trans,
            const anim::SkeletalMeshComponent& SkelMesh) {
            if (!SkelMesh.Visible) {
                return;
            }
            const auto* Modular = ActiveWorld.TryGet<anim::ModularCharacterComponent>(Entity);
            const bool HasModularSlots =
                (Modular != nullptr && Modular->Enabled &&
                 (!Modular->HeadMeshPath.empty() || !Modular->HairMeshPath.empty() || !Modular->TopMeshPath.empty() ||
                  !Modular->BottomMeshPath.empty() || !Modular->ShoesMeshPath.empty() ||
                  !Modular->AccessoryMeshPath.empty()));
            if (SkelMesh.MeshAssetPath.empty() && !HasModularSlots) {
                return;
            }
            Scene.UsePbrPipeline = true;

            world::EntityId PoseOwner = Entity;
            const world::TransformComponent* EffectiveTrans = &Trans;
            std::string_view OwnerSkeletonPath = SkelMesh.SkeletonAssetPath;
            if (SkelMesh.MasterPoseEntityUuid.IsValid()) {
                const world::EntityId MasterEnt = ActiveWorld.FindEntityByUuid(SkelMesh.MasterPoseEntityUuid);
                if (ActiveWorld.IsAlive(MasterEnt) && MasterEnt != Entity) {
                    const auto* MasterSkelMesh = ActiveWorld.TryGet<anim::SkeletalMeshComponent>(MasterEnt);
                    const std::string_view MasterSkelPath = (MasterSkelMesh != nullptr)
                        ? std::string_view(MasterSkelMesh->SkeletonAssetPath)
                        : std::string_view{};
                    bool CompatibleMaster = true;
                    if (!SkelMesh.SkeletonAssetPath.empty() && !MasterSkelPath.empty()) {
                        CompatibleMaster = Assets.ResolveCookedPath(SkelMesh.SkeletonAssetPath) ==
                            Assets.ResolveCookedPath(MasterSkelPath);
                    } else if (!SkelMesh.MeshAssetPath.empty() && !MasterSkelPath.empty()) {
                        CompatibleMaster =
                            IsPartMeshCompatibleWithSkeleton(Assets, SkelMesh.MeshAssetPath, MasterSkelPath);
                    }
                    if (CompatibleMaster) {
                        PoseOwner = MasterEnt;
                        OwnerSkeletonPath = MasterSkelPath;
                        if (const auto* MasterTrans = ActiveWorld.TryGet<world::TransformComponent>(MasterEnt)) {
                            EffectiveTrans = MasterTrans;
                        }
                    } else {
                        const auto* NameComp = ActiveWorld.TryGet<world::NameComponent>(Entity);
                        PLANA_LOG_WARN(
                            "Runtime",
                            "Rejected MasterPose palette sharing for entity '{}' due to incompatible skeleton",
                            (NameComp != nullptr) ? NameComp->Name : std::string{}
                        );
                        if (SkelMesh.SkeletonAssetPath.empty()) {
                            return;
                        }
                    }
                }
            }

            const SharedBonePaletteSlice SharedPalette = AcquireSharedPalette(PoseOwner);
            const auto CurrMorphs = Anim.FindActiveMorphWeights(PoseOwner);
            const u64 PoseKey = PoseOwner.Pack64();
            const auto PrevMorphIt = PrevEntityMorphWeights.find(PoseKey);
            const bool HasPrevMorphHistory = (PrevMorphIt != PrevEntityMorphWeights.end());
            const std::span<const anim::ActiveMorphWeightEntry> PrevMorphs = HasPrevMorphHistory
                ? std::span<const anim::ActiveMorphWeightEntry>(PrevMorphIt->second)
                : std::span<const anim::ActiveMorphWeightEntry>{};
            if (!NextEntityMorphWeights.contains(PoseKey)) {
                NextEntityMorphWeights.emplace(
                    PoseKey,
                    std::vector<anim::ActiveMorphWeightEntry>(CurrMorphs.begin(), CurrMorphs.end())
                );
            }

            f32 RagdollBoundsOverride = 0.0f;
            if (const auto* Rag = ActiveWorld.TryGet<physics::RagdollComponent>(PoseOwner);
                Rag != nullptr && (Rag->IsPhysicsActive() || Rag->IsRecovering())) {
                RagdollBoundsOverride =
                    Rag->IsPhysicsActive() ? Rag->CurrentBoundsRadiusM : std::max(1.85f, Rag->CurrentBoundsRadiusM);
            }

            u32 PartSubIdx = 0u;
            const auto EmitSkinnedPart = [&](std::string_view MeshPath, bool CheckModularCompat) {
                if (MeshPath.empty()) {
                    return;
                }
                if (CheckModularCompat && !OwnerSkeletonPath.empty() &&
                    !IsPartMeshCompatibleWithSkeleton(Assets, MeshPath, OwnerSkeletonPath)) {
                    const auto* NameComp = ActiveWorld.TryGet<world::NameComponent>(Entity);
                    PLANA_LOG_WARN(
                        "Runtime",
                        "Rejected modular part mesh '{}' on entity '{}': skeleton incompatible with '{}'",
                        MeshPath,
                        (NameComp != nullptr) ? NameComp->Name : std::string{},
                        OwnerSkeletonPath
                    );
                    return;
                }
                render::RenderObject Obj{};
                Obj.EntityId = Entity.Pack64();
                Obj.CookedMeshPath = std::string(MeshPath);
                Obj.MaterialOverridePath = SkelMesh.MaterialOverridePath;
                Obj.WorldPosition = EffectiveTrans->Position;
                Obj.Rotation = EffectiveTrans->Rotation;
                Obj.Scale = EffectiveTrans->Scale;
                Obj.TintColor = SkelMesh.TintColor;
                Obj.UvScale = SkelMesh.UvScale;
                Obj.CastShadows = SkelMesh.CastShadows;
                Obj.WaitForAssetLoad = WaitForAssets;
                Obj.BoundsRadiusOverride = RagdollBoundsOverride;
                Obj.LodBias = EngineParams.MeshLodBias;
                Obj.ForcedLodLevel = EngineParams.ForceMeshLod;

                if (SharedPalette.HasPalette) {
                    Obj.HasSkinning = true;
                    Obj.BonePaletteOffset = SharedPalette.Offset;
                    Obj.PrevBonePaletteOffset = SharedPalette.PrevOffset;
                    Obj.BoneCount = SharedPalette.Count;
                }

                if (!CurrMorphs.empty() || !PrevMorphs.empty()) {
                    const auto MorphEntriesMatch = [](const anim::ActiveMorphWeightEntry& Lhs,
                                                      const anim::ActiveMorphWeightEntry& Rhs) {
                        if (!Lhs.MorphTargetName.empty() || !Rhs.MorphTargetName.empty()) {
                            return Lhs.MorphTargetName == Rhs.MorphTargetName;
                        }
                        return Lhs.MorphTargetIndex == Rhs.MorphTargetIndex;
                    };
                    const auto StartOff = static_cast<u32>(Scene.MorphChannels.size());
                    for (const anim::ActiveMorphWeightEntry& Cm : CurrMorphs) {
                        if (!Cm.MeshLogicalPath.empty() && Cm.MeshLogicalPath != MeshPath) {
                            continue;
                        }
                        f32 PrevVal = HasPrevMorphHistory ? 0.0f : Cm.Weight;
                        if (HasPrevMorphHistory) {
                            for (const anim::ActiveMorphWeightEntry& Pm : PrevMorphs) {
                                if ((Pm.MeshLogicalPath.empty() || Pm.MeshLogicalPath == MeshPath) &&
                                    MorphEntriesMatch(Cm, Pm)) {
                                    PrevVal = Pm.Weight;
                                    break;
                                }
                            }
                        }
                        Scene.MorphChannels.push_back(
                            render::RenderMorphWeight{
                                .TargetName = Cm.MorphTargetName,
                                .TargetIndex = Cm.MorphTargetIndex,
                                .Weight = Cm.Weight,
                                .PrevWeight = PrevVal,
                            }
                        );
                    }
                    if (HasPrevMorphHistory) {
                        for (const anim::ActiveMorphWeightEntry& Pm : PrevMorphs) {
                            if (std::abs(Pm.Weight) <= 1e-4f ||
                                (!Pm.MeshLogicalPath.empty() && Pm.MeshLogicalPath != MeshPath)) {
                                continue;
                            }
                            bool StillActive = false;
                            for (const anim::ActiveMorphWeightEntry& Cm : CurrMorphs) {
                                if ((Cm.MeshLogicalPath.empty() || Cm.MeshLogicalPath == MeshPath) &&
                                    MorphEntriesMatch(Cm, Pm)) {
                                    StillActive = true;
                                    break;
                                }
                            }
                            if (!StillActive) {
                                Scene.MorphChannels.push_back(
                                    render::RenderMorphWeight{
                                        .TargetName = Pm.MorphTargetName,
                                        .TargetIndex = Pm.MorphTargetIndex,
                                        .Weight = 0.0f,
                                        .PrevWeight = Pm.Weight,
                                    }
                                );
                            }
                        }
                    }
                    Obj.MorphChannelOffset = StartOff;
                    Obj.MorphChannelCount = static_cast<u32>(Scene.MorphChannels.size()) - StartOff;
                }

                PopulatePrevTransform(Obj, PartSubIdx++);
                Scene.Objects.push_back(std::move(Obj));
            };

            if (!SkelMesh.MeshAssetPath.empty()) {
                const asset::CookedModelEntry* Prefab = Assets.FindModelPrefab(SkelMesh.MeshAssetPath);
                if (Prefab != nullptr && !Prefab->Nodes.empty()) {
                    std::vector<std::string_view> EmittedPaths;
                    EmittedPaths.reserve(Prefab->Nodes.size());
                    for (const asset::CookedModelNodeDesc& Node : Prefab->Nodes) {
                        if (Node.MeshLogicalPath.empty()) {
                            continue;
                        }
                        if (std::ranges::find(EmittedPaths, std::string_view(Node.MeshLogicalPath)) !=
                            EmittedPaths.end()) {
                            continue;
                        }
                        EmittedPaths.push_back(Node.MeshLogicalPath);
                        EmitSkinnedPart(Node.MeshLogicalPath, false);
                    }
                } else {
                    EmitSkinnedPart(SkelMesh.MeshAssetPath, false);
                }
            }

            if (HasModularSlots) {
                EmitSkinnedPart(Modular->HeadMeshPath, true);
                EmitSkinnedPart(Modular->HairMeshPath, true);
                EmitSkinnedPart(Modular->TopMeshPath, true);
                EmitSkinnedPart(Modular->BottomMeshPath, true);
                EmitSkinnedPart(Modular->ShoesMeshPath, true);
                EmitSkinnedPart(Modular->AccessoryMeshPath, true);
            }
        }
    );

    if (AgeDebugPrimitives) {
        PrevObjectTransforms = std::move(NextObjectTransforms);
        PrevEntityBonePalettes = std::move(NextEntityBonePalettes);
        PrevEntityMorphWeights = std::move(NextEntityMorphWeights);
    }

    if (EngineParams.DrawPhysicsColliders || EngineParams.DrawPhysicsContacts || EngineParams.DrawPhysicsVelocities ||
        EngineParams.DrawPhysicsConstraints) {
        physics::PhysicsDebugDrawSettings PhysDbg{};
        PhysDbg.DrawColliders = EngineParams.DrawPhysicsColliders;
        PhysDbg.DrawContacts = EngineParams.DrawPhysicsContacts;
        PhysDbg.DrawVelocities = EngineParams.DrawPhysicsVelocities;
        PhysDbg.DrawConstraints = EngineParams.DrawPhysicsConstraints;
        Physics.EmitDebugDraw(ActiveWorld, ActiveWorld.GetDebugDraw(), Scene.Camera.WorldOrigin, PhysDbg);
    }

    if (EngineParams.DrawHumanoidSkeleton) {
        EmitHumanoidSkeletonDebugDraw(ActiveWorld, Anim, Assets);
    }

    if (EngineParams.DrawWorldOriginAxes && !Scene.Objects.empty()) {
        world::DebugDrawBuffer TempAxes;
        TempAxes.AddWorldAxes(core::WorldPos64{0.0, 0.05, 0.0}, 1.5f, true, 1);
        for (const world::DebugLineCommand& Cmd : TempAxes.GetLines()) {
            Scene.DebugLines.push_back(
                render::DebugLineSegment{
                    .CameraRelativeStart = Cmd.Start.ToCameraRelative(Scene.Camera.WorldOrigin),
                    .CameraRelativeEnd = Cmd.End.ToCameraRelative(Scene.Camera.WorldOrigin),
                    .Color = Cmd.Color,
                    .DepthTest = Cmd.DepthTest,
                }
            );
        }
    }

    const auto RawDebugLines = ActiveWorld.GetDebugDraw().GetLines();
    Scene.DebugLines.reserve(Scene.DebugLines.size() + RawDebugLines.size());
    for (const world::DebugLineCommand& Cmd : RawDebugLines) {
        Scene.DebugLines.push_back(
            render::DebugLineSegment{
                .CameraRelativeStart = Cmd.Start.ToCameraRelative(Scene.Camera.WorldOrigin),
                .CameraRelativeEnd = Cmd.End.ToCameraRelative(Scene.Camera.WorldOrigin),
                .Color = Cmd.Color,
                .DepthTest = Cmd.DepthTest,
            }
        );
    }

    if (AgeDebugPrimitives) {
        ActiveWorld.GetDebugDraw().EndFrame();
    }
    return Scene;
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

    // 1. Input & Live Hot-Reload stage (poll immediately in Headless, every 100ms in Window)
    core::Timer StageTimer;
    {
        PLANA_PROFILE_SCOPE("Stage::Input");
        if (Config.Mode == RuntimeMode::Headless || HotReloadPollTimer.ElapsedMillis() >= 100.0) {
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
        LatchedPressedMask = 0;
        LatchedReleasedMask = 0;
        LatchedKeysPressedMask = {};
        LatchedKeysReleasedMask = {};
        LatchedScrollDelta = 0.0f;
        LatchedRigLookDelta = core::Vec2{0.0f, 0.0f};
    }

    LatchedPressedMask |= Context.Input.PressedMask;
    LatchedReleasedMask |= Context.Input.ReleasedMask;
    for (usize Word = 0; Word < platform::KeyBitWordCount; ++Word) {
        LatchedKeysPressedMask[Word] |= Context.Input.KeysPressedMask[Word];
        LatchedKeysReleasedMask[Word] |= Context.Input.KeysReleasedMask[Word];
    }
    LatchedScrollDelta += Context.Input.ScrollDelta;
    if (FreeCameraEnabled && !SimulationInputSuppressed &&
        (Config.Mode == RuntimeMode::Headless || Context.Input.IsDown(platform::InputButton::SecondaryAction))) {
        LatchedRigLookDelta += Context.Input.LookDelta;
    }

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
            Context.Input.PressedMask = LatchedPressedMask;
            Context.Input.ReleasedMask = LatchedReleasedMask;
            Context.Input.KeysPressedMask = LatchedKeysPressedMask;
            Context.Input.KeysReleasedMask = LatchedKeysReleasedMask;
            Context.Input.ScrollDelta = LatchedScrollDelta;
            TickRigLookDelta = LatchedRigLookDelta;
            LatchedPressedMask = 0;
            LatchedReleasedMask = 0;
            LatchedKeysPressedMask = {};
            LatchedKeysReleasedMask = {};
            LatchedScrollDelta = 0.0f;
            LatchedRigLookDelta = core::Vec2{0.0f, 0.0f};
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
        const platform::ResolvedInputActions Resolved = InputActions.Evaluate(ActionInput);

        gameplay::GameModuleContext GameCtx = MakeGameContext();
        gameplay::GameStepInfo GameStep{};
        GameStep.FrameIndex = Context.FrameIndex;
        GameStep.SimTick = Context.SimTick;
        GameStep.FixedDeltaSeconds = Config.FixedTimestepSeconds;
        GameStep.EffectiveSimDeltaSeconds = EffectiveSimDt;
        GameStep.SimulationPaused = SimulationPaused;
        GameStep.FreeCameraEnabled = FreeCameraEnabled;
        GameStep.SimulationInputSuppressed = SimulationInputSuppressed;
        GameStep.RawInput = ActionInput;
        GameStep.ResolvedInput = &Resolved;

        if (Config.DemoScene == render::DemoSceneKind::WorldScene) {
            const bool ModuleHandlesCharInput =
                (Config.GameModule != nullptr && Config.GameModule->HandlesCharacterInput());
            if (!ModuleHandlesCharInput) {
                ActiveWorld.EachDeterministic<physics::CharacterControllerComponent>(
                    [&](world::EntityId /*Ent*/, physics::CharacterControllerComponent& Char) {
                        if (!Char.Enabled || !Char.PlayerControlled) {
                            return;
                        }
                        Char.MoveInput = Resolved.MoveVector;
                        Char.SprintHeld = Resolved.SprintHeld;
                        Char.CrouchHeld = Resolved.CrouchHeld;
                        Char.JumpHeld = Resolved.JumpHeld;
                        if (Resolved.JumpPressed) {
                            Char.JumpRequested = true;
                        }
                        if (Resolved.InteractPressed) {
                            Char.InteractRequested = true;
                        }
                    }
                );
            }

            if (Config.GameModule != nullptr) {
                Config.GameModule->OnStage(gameplay::GameStage::Input, GameCtx, GameStep);
            }
        }

        if (Config.DemoScene == render::DemoSceneKind::WorldScene) {
            HandOffRootMotionToPhysics(ActiveWorld, Anim);

            if (Config.GameModule != nullptr) {
                Config.GameModule->OnStage(gameplay::GameStage::PrePhysics, GameCtx, GameStep);
            }

            EvaluateHighImpactRagdollTriggers(ActiveWorld, Physics, Anim);

            Physics.SyncFromWorld(ActiveWorld, EffectiveSimDt);
        }
        InvokeStage(FrameStage::PrePhysics, Context);
        CurrentStageMs[static_cast<usize>(FrameStage::PrePhysics)] += StageTimer.LapSeconds() * 1000.0;

        ActiveWorld.StepSimulation(Config.FixedTimestepSeconds, SimSpeed);
        if (Config.DemoScene == render::DemoSceneKind::WorldScene && EffectiveSimDt > 0.0) {
            Physics.Step(ActiveWorld, EffectiveSimDt);
        }
        InvokeStage(FrameStage::Physics, Context);
        CurrentStageMs[static_cast<usize>(FrameStage::Physics)] += StageTimer.LapSeconds() * 1000.0;

        if (Config.DemoScene == render::DemoSceneKind::WorldScene) {
            Physics.SyncToWorld(ActiveWorld);
        }
        ActiveWorld.SyncTransforms();
        InvokeStage(FrameStage::TransformSync, Context);
        CurrentStageMs[static_cast<usize>(FrameStage::TransformSync)] += StageTimer.LapSeconds() * 1000.0;

        if (Config.DemoScene == render::DemoSceneKind::WorldScene) {
            const auto StepDtF = static_cast<f32>(EffectiveSimDt);

            if (Config.GameModule != nullptr) {
                Config.GameModule->OnStage(gameplay::GameStage::PostPhysics, GameCtx, GameStep);
            }

            SyncPostPhysicsHumanoidState(
                ActiveWorld,
                Physics,
                Anim,
                Assets,
                StepDtF,
                UseDeterministicDt,
                Tuning.GetEngineParams().DrawHumanoidSkeleton
            );

            if (Config.GameModule != nullptr) {
                Config.GameModule->OnStage(gameplay::GameStage::PreAnim, GameCtx, GameStep);
            }

            (void)CameraRig.Step(ActiveWorld, Physics, Resolved.LookDelta, StepDtF);
            ActiveWorld.SyncTransforms();
        }
        InvokeStage(FrameStage::PostPhysics, Context);
        ActiveWorld.FlushCommands();
        CurrentStageMs[static_cast<usize>(FrameStage::PostPhysics)] += StageTimer.LapSeconds() * 1000.0;

        if (Config.DemoScene == render::DemoSceneKind::WorldScene) {
            core::WorldPos64 ViewerPos{0.0, 0.0, 0.0};
            bool FoundViewer = false;
            ActiveWorld.EachDeterministic<world::TransformComponent, world::CameraComponent>(
                [&](world::EntityId /*CamEnt*/,
                    const world::TransformComponent& CamTrans,
                    const world::CameraComponent& CamComp) {
                    if (!FoundViewer || CamComp.Primary) {
                        ViewerPos = CamTrans.Position;
                        if (CamComp.Primary) {
                            FoundViewer = true;
                        }
                    }
                }
            );
            Anim.SetViewerWorldPosition(ViewerPos);
            const world::EngineTuningParams& EngParams = Tuning.GetEngineParams();
            Anim.SetLodThrottleConfig(
                anim::AnimLodThrottleConfig{
                    .Enabled = EngParams.EnableAnimLodThrottling,
                    .HalfRateDistanceM = std::max(1.0f, EngParams.AnimLodHalfRateDistanceM),
                    .QuarterRateDistanceM =
                        std::max(EngParams.AnimLodHalfRateDistanceM + 1.0f, EngParams.AnimLodQuarterRateDistanceM),
                }
            );
            Anim.Step(ActiveWorld, Assets, Jobs, static_cast<f32>(EffectiveSimDt), UseDeterministicDt);
        }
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
        if (IsGraphicsActive()) {
            if (Config.DemoScene == render::DemoSceneKind::WorldScene) {
                const bool SyncAssets = Config.DeterministicClock && (Config.Mode == RuntimeMode::Headless);
                render::RenderScene Built = BuildWorldRenderScene(true, SyncAssets);
                Built.DeltaSeconds = static_cast<f32>(FrameDt);
                RendererLayer->SetRenderScene(std::move(Built));
            } else {
                RendererLayer->SyncDemoScene(Context.FrameIndex, Context.SimTick, Config.FixedTimestepSeconds);
            }
        } else if (Config.DemoScene == render::DemoSceneKind::WorldScene) {
            ActiveWorld.SyncTransforms();
            ActiveWorld.GetDebugDraw().EndFrame();
        }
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
    Stats.LastFrameTimeMs = FrameWallMs;
    Stats.TotalWallTimeMs += FrameWallMs;
    Stats.MaxFrameTimeMs = std::max(Stats.MaxFrameTimeMs, FrameWallMs);
    Stats.AvgFrameTimeMs = Stats.TotalWallTimeMs / static_cast<f64>(Stats.FramesExecuted);
    Stats.LastFrameArenaBytes = FrameAllocator->GetUsedBytes();
    Stats.PeakFrameArenaBytes = std::max(Stats.PeakFrameArenaBytes, FrameAllocator->GetPeakBytes());

    for (usize Idx = 0; Idx < CurrentStageMs.size(); ++Idx) {
        RecordStageDuration(static_cast<FrameStage>(Idx), CurrentStageMs[Idx]);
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

nlohmann::json Runtime::CapturePerfSnapshot(bool ResetPeaks) {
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
             {"sim_ticks_executed", Stats.SimTicksExecuted},
             {"last_frame_time_ms", Stats.LastFrameTimeMs},
             {"total_wall_time_ms", Stats.TotalWallTimeMs},
             {"avg_frame_time_ms", Stats.AvgFrameTimeMs},
             {"max_frame_time_ms", Stats.MaxFrameTimeMs},
             {"peak_frame_arena_bytes", Stats.PeakFrameArenaBytes},
             {"hot_reload_events_applied", Stats.HotReloadEventsApplied},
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
        {"tuning", Tuning.Inspect()},
        {"world", ActiveWorld.Inspect()},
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

void Runtime::RecordStageDuration(FrameStage Stage, f64 DurationMs) noexcept {
    const auto Idx = static_cast<usize>(Stage);
    if (Idx >= Stats.StageTimings.size()) {
        return;
    }
    StageTimingStats& Entry = Stats.StageTimings[Idx];
    Entry.LastMs = DurationMs;
    Entry.TotalMs += DurationMs;
    Entry.MaxMs = std::max(Entry.MaxMs, DurationMs);
    if (Stats.FramesExecuted > 0) {
        Entry.AvgMs = Entry.TotalMs / static_cast<f64>(Stats.FramesExecuted);
    }
}

void Runtime::ApplyFreeCameraInput(const platform::InputFrame& Input, f64 DeltaSeconds) {
    if (Config.DemoScene != render::DemoSceneKind::WorldScene) {
        return;
    }

    const bool HasMove = glm::dot(Input.MoveAxis, Input.MoveAxis) > 1e-6f ||
        Input.IsDown(platform::InputButton::Jump) || Input.IsDown(platform::InputButton::Crouch);
    const bool HasLook =
        Input.IsDown(platform::InputButton::SecondaryAction) && glm::dot(Input.LookDelta, Input.LookDelta) > 1e-6f;
    if (!HasMove && !HasLook) {
        return;
    }

    const world::EngineTuningParams& Params = Tuning.GetEngineParams();
    f32 Speed = Params.CameraMoveSpeed;
    if (Input.IsDown(platform::InputButton::Sprint)) {
        Speed *= Params.CameraSprintMultiplier;
    }

    ActiveWorld.EachDeterministic<world::NameComponent, world::TransformComponent, world::CameraComponent>(
        [&](world::EntityId /*Entity*/,
            const world::NameComponent& NameComp,
            world::TransformComponent& Trans,
            const world::CameraComponent& Cam) {
            if (!Cam.Primary || NameComp.Tag != "FreeCamera") {
                return;
            }

            if (HasLook) {
                const f32 YawDelta = Input.LookDelta.x * Params.CameraLookSensitivity;
                const f32 PitchDelta = -Input.LookDelta.y * Params.CameraLookSensitivity;

                const core::Vec3 CurForward = Trans.GetForward();
                const core::Vec3 CurRight = Trans.GetRight();
                const f32 CurPitch = std::asin(std::clamp(CurForward.y, -1.0f, 1.0f));
                const f32 HorizLenSq = CurForward.x * CurForward.x + CurForward.z * CurForward.z;
                const f32 CurYaw = (HorizLenSq > 1e-6f) ? std::atan2(CurForward.x, -CurForward.z)
                                                        : std::atan2(-CurRight.z, CurRight.x);

                constexpr f32 MaxPitch = glm::radians(89.0f);
                const f32 NewPitch = std::clamp(CurPitch + PitchDelta, -MaxPitch, MaxPitch);
                const f32 NewYaw = CurYaw + YawDelta;

                const core::Quat YawQuat = glm::angleAxis(-NewYaw, core::Vec3{0.0f, 1.0f, 0.0f});
                const core::Quat PitchQuat = glm::angleAxis(NewPitch, core::Vec3{1.0f, 0.0f, 0.0f});
                Trans.Rotation = glm::normalize(YawQuat * PitchQuat);
                if (Trans.ParentUuid.IsValid()) {
                    Trans.LocalRotation = Trans.Rotation;
                }
            }

            if (HasMove) {
                core::Vec3 LocalDir = Trans.GetRight() * Input.MoveAxis.x + Trans.GetForward() * Input.MoveAxis.y;
                if (Input.IsDown(platform::InputButton::Jump)) {
                    LocalDir += core::Vec3{0.0f, 1.0f, 0.0f};
                }
                if (Input.IsDown(platform::InputButton::Crouch)) {
                    LocalDir -= core::Vec3{0.0f, 1.0f, 0.0f};
                }
                if (glm::dot(LocalDir, LocalDir) > 1e-6f) {
                    LocalDir = glm::normalize(LocalDir);
                    const core::Vec3 StepDelta = LocalDir * (Speed * static_cast<f32>(DeltaSeconds));
                    if (Trans.ParentUuid.IsValid()) {
                        Trans.LocalOffset += StepDelta;
                    }
                    Trans.Position = Trans.Position.Translated(StepDelta);
                }
            }
        }
    );
}

}  // namespace plana::runtime
