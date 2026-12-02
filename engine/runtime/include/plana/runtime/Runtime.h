#pragma once

#include <array>
#include <functional>
#include <memory>
#include <nlohmann/json_fwd.hpp>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "plana/anim/AnimationSystem.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Memory.h"
#include "plana/core/Timer.h"
#include "plana/core/Types.h"
#include "plana/gameplay/GameModule.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/FileWatcher.h"
#include "plana/platform/InputActionMap.h"
#include "plana/platform/Platform.h"
#include "plana/render/Renderer.h"
#include "plana/runtime/CameraRigSystem.h"
#include "plana/runtime/RenderLookTuning.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/TuningDomainRegistry.h"
#include "plana/world/TuningStore.h"
#include "plana/world/World.h"

namespace plana::runtime {

enum class RuntimeMode : u8 {
    Headless = 0,
    Window = 1,
};

enum class GraphicsMode : u8 {
    Auto = 0,
    Enabled = 1,
    Disabled = 2,
};

// Explicit update pipeline stages matching ARCHITECTURE.md §3.3 (the ECS SystemScheduler stages):
// Input -> PrePhysics -> Physics -> TransformSync -> PostPhysics -> Anim -> RenderSync -> Render
using FrameStage = world::SystemStage;

[[nodiscard]] const char* FrameStageToString(FrameStage Stage) noexcept;

struct FrameContext {
    u64 FrameIndex = 0;
    u64 SimTick = 0;
    f64 FixedDeltaSeconds = 1.0 / 60.0;
    f64 FrameDeltaSeconds = 0.0;
    f64 InterpolationAlpha = 0.0;
    u64 RandomSeed = 0;
    platform::InputFrame Input{};
};

struct RuntimeConfig {
    std::string InstanceName = "plana-0";
    RuntimeMode Mode = RuntimeMode::Headless;
    GraphicsMode Graphics = GraphicsMode::Auto;
    bool EnableGpuValidation = true;
    bool EnableVSync = true;
    render::DemoSceneKind DemoScene = render::DemoSceneKind::RotatingCube;
    platform::WindowDesc Window{};
    f64 FixedTimestepSeconds = 1.0 / 60.0;
    u64 RandomSeed = 0x504C414E415F4D30ULL;
    u32 WorkerThreads = 0;
    usize FrameArenaBytes = 4ULL * 1024ULL * 1024ULL;
    u64 MaxFrames = 0;
    // Leading frames that still execute normally but are excluded from the wall-clock and CPU-stage
    // timing aggregates (total/avg/max), so benchmarks measure steady state instead of startup
    // costs such as shader compilation, pipeline creation, and first asset uploads.
    u64 TimingWarmupFrames = 0;
    bool DeterministicClock = true;

    // M2/M3: VFS, Async Asset Manifest, Declarative Scene, Tuning / Hot Reload, and Agent IPC.
    std::string ContentRootDir;
    std::string AssetManifestPath = "cooked/asset_manifest.json";
    std::string InitialScenePath;
    std::string TuningConfigPath;
    // Writable 'captures' VFS mount for screenshots; empty picks '<repo>/build/captures' (VfsConfig::CaptureDir).
    std::string CaptureDir;
    // Lets trusted callers (CLI arguments, tests, DevTools) pass physical paths to LoadScene/SaveScene/LoadTuning.
    // Agent RPCs never get this: they resolve through VirtualFileSystem::ResolveMounted*Path.
    bool AllowPhysicalPaths = true;
    bool EnableHotReload = true;
    // Minimum wall-clock interval between Hot Reload polls. Unset: Headless polls every frame (tests rely on
    // immediate reloads) and windowed modes every 100 ms. Benchmarks disable Hot Reload instead, since each
    // Headless poll reads and hashes every watched file.
    std::optional<u32> HotReloadPollIntervalMs;
    bool EnableAgentIpc = false;
    u16 AgentIpcPort = 0;

    // Optional non-owning title/sample gameplay module (games/* or samples/*).
    gameplay::IGameModule* GameModule = nullptr;
};

struct StageTimingStats {
    f64 LastMs = 0.0;
    f64 TotalMs = 0.0;
    f64 AvgMs = 0.0;
    f64 MaxMs = 0.0;
};

struct RuntimeStats {
    u64 FramesExecuted = 0;
    // Frames that contributed to the timing aggregates (FramesExecuted minus the warm-up frames).
    u64 TimedFrames = 0;
    u64 SimTicksExecuted = 0;
    f64 LastFrameTimeMs = 0.0;
    // Total/Avg/Max cover only the TimedFrames; LastFrameTimeMs always reflects the latest frame.
    f64 TotalWallTimeMs = 0.0;
    f64 AvgFrameTimeMs = 0.0;
    f64 MaxFrameTimeMs = 0.0;
    usize LastFrameArenaBytes = 0;
    usize PeakFrameArenaBytes = 0;
    u64 HotReloadEventsApplied = 0;
    std::array<StageTimingStats, static_cast<usize>(FrameStage::Count)> StageTimings{};
};

using StageCallback = std::function<void(const FrameContext&, core::JobSystem&, core::LinearAllocator&)>;
using FrameBoundaryHook = std::function<void()>;

class Runtime {
public:
    Runtime();
    ~Runtime();

    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;

    bool Initialize(const RuntimeConfig& InConfig);
    void Shutdown();

    [[nodiscard]] bool IsInitialized() const noexcept {
        return Initialized;
    }
    [[nodiscard]] bool IsGraphicsActive() const noexcept;

    u64 RegisterStageCallback(FrameStage Stage, StageCallback Callback);
    void UnregisterStageCallback(FrameStage Stage, u64 CallbackId);
    u64 RegisterFrameBoundaryHook(FrameBoundaryHook Hook);
    void UnregisterFrameBoundaryHook(u64 HookId);

    void SetSceneMode(render::DemoSceneKind Kind) noexcept;
    [[nodiscard]] render::DemoSceneKind GetSceneMode() const noexcept {
        return Config.DemoScene;
    }

    void SetFreeCameraEnabled(bool Enabled) noexcept {
        FreeCameraEnabled = Enabled;
    }
    [[nodiscard]] bool IsFreeCameraEnabled() const noexcept {
        return FreeCameraEnabled;
    }

    void SetSimulationInputSuppressed(bool Suppressed) noexcept {
        SimulationInputSuppressed = Suppressed;
    }
    [[nodiscard]] bool IsSimulationInputSuppressed() const noexcept {
        return SimulationInputSuppressed;
    }

    void SetSimulationPaused(bool Paused) noexcept {
        SimulationPaused = Paused;
    }
    [[nodiscard]] bool IsSimulationPaused() const noexcept {
        return SimulationPaused;
    }

    // Declarative .scene.json and Tuning management (auto-registers files for Hot Reload).
    bool LoadScene(std::string_view LogicalOrPhysicalPath, std::string& OutError);
    bool SaveScene(std::string_view LogicalOrPhysicalPath, std::string& OutError);
    // Writes only the given edited fields into the scene file on disk (SceneSerializer::PatchSceneFile).
    bool PatchScene(
        std::string_view LogicalOrPhysicalPath,
        std::span<const world::SceneFieldEdit> Edits,
        std::string& OutError
    );
    // Scene file the active world was last loaded from (empty after ClearWorldScene).
    [[nodiscard]] const std::string& GetLoadedScenePath() const noexcept {
        return WatchedSceneLogicalPath;
    }
    void ClearWorldScene(std::string_view NewSceneName = "empty");

    bool LoadTuning(std::string_view LogicalOrPhysicalPath, std::string& OutError);
    bool SaveTuning(std::string_view LogicalOrPhysicalPath, std::string& OutError);
    u32 PollHotReload();

    // Extracts an immutable RenderScene snapshot from ActiveWorld (WorldPos64 -> Camera-Relative).
    [[nodiscard]] render::RenderScene BuildWorldRenderScene(bool AgeDebugPrimitives, bool WaitForAssets = false);

    // Synchronizes ActiveWorld to Renderer and captures an RGBA8 offscreen image on demand.
    [[nodiscard]] bool RenderAndCaptureOffscreen(render::ImageRgba8& OutImage, bool WaitForAssets = true);

    // Executes a single frame (returns false if uninitialized or quit was requested).
    bool StepFrame();

    // Steps up to `FrameCount` frames deterministically. Returns actual frames executed.
    u64 StepFrames(u64 FrameCount);

    // Runs until quit is requested or `Config.MaxFrames` is reached.
    RuntimeStats Run();

    [[nodiscard]] core::JobSystem& GetJobSystem() noexcept {
        return Jobs;
    }
    [[nodiscard]] const core::JobSystem& GetJobSystem() const noexcept {
        return Jobs;
    }

    [[nodiscard]] platform::Platform& GetPlatform() noexcept {
        return PlatformLayer;
    }
    [[nodiscard]] const platform::Platform& GetPlatform() const noexcept {
        return PlatformLayer;
    }

    [[nodiscard]] platform::VirtualFileSystem& GetVfs() noexcept {
        return Vfs;
    }
    [[nodiscard]] const platform::VirtualFileSystem& GetVfs() const noexcept {
        return Vfs;
    }

    [[nodiscard]] platform::FileWatcher& GetFileWatcher() noexcept {
        return Watcher;
    }
    [[nodiscard]] const platform::FileWatcher& GetFileWatcher() const noexcept {
        return Watcher;
    }

    [[nodiscard]] asset::AssetManager& GetAssetManager() noexcept {
        return Assets;
    }
    [[nodiscard]] const asset::AssetManager& GetAssetManager() const noexcept {
        return Assets;
    }

    [[nodiscard]] world::World& GetWorld() noexcept {
        return ActiveWorld;
    }
    [[nodiscard]] const world::World& GetWorld() const noexcept {
        return ActiveWorld;
    }

    [[nodiscard]] world::TuningStore& GetTuning() noexcept {
        return Tuning;
    }
    [[nodiscard]] const world::TuningStore& GetTuning() const noexcept {
        return Tuning;
    }

    [[nodiscard]] world::TuningDomainRegistry& GetTuningRegistry() noexcept {
        return TuningRegistry;
    }
    [[nodiscard]] const world::TuningDomainRegistry& GetTuningRegistry() const noexcept {
        return TuningRegistry;
    }

    [[nodiscard]] gameplay::IGameModule* GetGameModule() const noexcept {
        return Config.GameModule;
    }
    // True when the loaded scene declares a `required_game_module` that differs from the attached
    // IGameModule (e.g. a vehicle sandbox scene opened in the engine-only `plana` runner): the scene
    // renders and simulates, but its game-rule interactions (vehicle enter/exit, ...) are inert.
    [[nodiscard]] bool IsSceneGameModuleMismatched() const noexcept {
        return SceneGameModuleMismatch;
    }

    [[nodiscard]] platform::InputActionMap& GetInputActions() noexcept {
        return InputActions;
    }
    [[nodiscard]] const platform::InputActionMap& GetInputActions() const noexcept {
        return InputActions;
    }

    [[nodiscard]] physics::PhysicsWorld& GetPhysics() noexcept {
        return Physics;
    }
    [[nodiscard]] const physics::PhysicsWorld& GetPhysics() const noexcept {
        return Physics;
    }

    [[nodiscard]] anim::AnimationSystem& GetAnimation() noexcept {
        return Anim;
    }
    [[nodiscard]] const anim::AnimationSystem& GetAnimation() const noexcept {
        return Anim;
    }

    // Engine (and game module) systems run per stage; Inspect() reports order and per-system timings.
    [[nodiscard]] world::SystemScheduler& GetSystems() noexcept {
        return Systems;
    }
    [[nodiscard]] const world::SystemScheduler& GetSystems() const noexcept {
        return Systems;
    }

    [[nodiscard]] CameraRigSystem& GetCameraRig() noexcept {
        return CameraRig;
    }
    [[nodiscard]] ToonLookStore& GetToonLook() noexcept {
        return ToonLook;
    }
    [[nodiscard]] const ToonLookStore& GetToonLook() const noexcept {
        return ToonLook;
    }
    [[nodiscard]] PostProcessLookStore& GetPostProcessLook() noexcept {
        return PostProcessLook;
    }
    [[nodiscard]] const PostProcessLookStore& GetPostProcessLook() const noexcept {
        return PostProcessLook;
    }
    [[nodiscard]] const CameraRigSystem& GetCameraRig() const noexcept {
        return CameraRig;
    }

    [[nodiscard]] render::Renderer* GetRenderer() noexcept {
        return RendererLayer.get();
    }
    [[nodiscard]] const render::Renderer* GetRenderer() const noexcept {
        return RendererLayer.get();
    }

    [[nodiscard]] core::LinearAllocator& GetFrameAllocator() noexcept {
        return *FrameAllocator;
    }
    [[nodiscard]] const RuntimeConfig& GetConfig() const noexcept {
        return Config;
    }
    [[nodiscard]] const RuntimeStats& GetStats() const noexcept {
        return Stats;
    }

    [[nodiscard]] nlohmann::json CapturePerfSnapshot(bool ResetPeaks = false);
    [[nodiscard]] nlohmann::json Inspect() const;

private:
    // Which Initialize() stages came up, so a failure tears down exactly those (see RollBackInitialize).
    struct InitRollback {
        bool VfsUp = false;
        bool JobsUp = false;
        bool AssetsUp = false;
        bool PhysicsUp = false;
        bool GameModuleUp = false;
        bool PlatformUp = false;
    };
    void RollBackInitialize(const InitRollback& Rollback);
    void RegisterCoreTuningDomains();
    // Registers the built-in engine systems, then the game module's systems, and builds the schedule.
    [[nodiscard]] bool RegisterEngineSystems();
    void CheckSceneGameModuleRequirement();
    void RefreshWatchedSceneAfterWrite(std::string_view LogicalOrPhysicalPath);
    [[nodiscard]] gameplay::GameModuleContext MakeGameContext() noexcept;
    void InvokeStage(FrameStage Stage, const FrameContext& Context);
    void RecordStageDuration(FrameStage Stage, f64 DurationMs, bool IsTimedFrame) noexcept;
    [[nodiscard]] nlohmann::json BuildCpuStageTimingsJson() const;
    void ApplyFreeCameraInput(const platform::InputFrame& Input, f64 DeltaSeconds);
    // Resolves the view-axis distance to a TrackTarget camera's focus entity (humanoids: face center).
    [[nodiscard]] bool ComputeCameraFocusTargetDistance(
        const world::TransformComponent& CameraTransform,
        const world::CameraComponent& Camera,
        f32& OutDistanceM
    ) const;
    // Advances every camera's smoothed CurrentFocusDistanceM once per frame before RenderSync.
    void UpdateCameraFocus(f32 DeltaSeconds);

    RuntimeConfig Config{};
    bool SceneGameModuleMismatch = false;
    RuntimeStats Stats{};
    core::JobSystem Jobs;
    platform::Platform PlatformLayer;
    platform::VirtualFileSystem Vfs;
    platform::FileWatcher Watcher;
    asset::AssetManager Assets;
    world::World ActiveWorld;
    world::TuningStore Tuning;
    world::TuningDomainRegistry TuningRegistry;
    platform::InputActionMap InputActions;
    physics::PhysicsWorld Physics;
    anim::AnimationSystem Anim;
    CameraRigSystem CameraRig;
    world::SystemScheduler Systems;
    // Per fixed tick inputs shared by the engine systems (filled in StepFrame before the stages run).
    struct SimTickState {
        platform::ResolvedInputActions Resolved{};
        f64 EffectiveSimDt = 0.0;
        f64 SimSpeed = 1.0;
        bool UseDeterministicDt = false;
    };
    SimTickState CurrentTick{};
    ToonLookStore ToonLook;
    PostProcessLookStore PostProcessLook;
    RenderLookLutCache LookLutCache;
    std::string WatchedSceneLogicalPath;
    std::string WatchedTuningLogicalPath;
    std::string WatchedManifestLogicalPath;
    std::string LastLoadedSceneText;

    std::unique_ptr<render::Renderer> RendererLayer;
    std::unique_ptr<core::LinearAllocator> FrameAllocator;
    core::FixedTimestepStepper Stepper;
    core::Timer WallTimer;
    core::Timer FrameTimer;
    core::Timer HotReloadPollTimer;
    struct StageCallbackEntry {
        u64 Id = 0;
        StageCallback Callback;
    };

    struct BoundaryHookEntry {
        u64 Id = 0;
        FrameBoundaryHook Hook;
    };

    struct CachedObjectTransform {
        core::WorldPos64 Position{0.0, 0.0, 0.0};
        core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
        core::Vec3 Scale{1.0f, 1.0f, 1.0f};
    };

    // Edge-triggered input (presses, releases, scroll, rig look) gathered over rendered frames until the next
    // fixed tick consumes it, so an edge that lands on a frame without a tick is never lost (RuntimeInput.cpp).
    struct InputLatch {
        u64 PressedMask = 0;
        u64 ReleasedMask = 0;
        std::array<u64, platform::KeyBitWordCount> KeysPressedMask{};
        std::array<u64, platform::KeyBitWordCount> KeysReleasedMask{};
        f32 ScrollDelta = 0.0f;
        core::Vec2 RigLookDelta{0.0f, 0.0f};

        void Reset() noexcept;
        // ORs this frame's edges in; LatchRigLook also accumulates the frame's look delta for the camera rig.
        void Accumulate(const platform::InputFrame& Input, bool LatchRigLook) noexcept;
        // Writes the latched edges into the first fixed tick's input, returns the rig look delta, and resets.
        [[nodiscard]] core::Vec2 ConsumeInto(platform::InputFrame& TickInput) noexcept;
    };

    core::Vec2 AccumulatedLookDelta{0.0f, 0.0f};
    InputLatch Latch;
    bool RightMouseLooking = false;
    bool FreeCameraEnabled = true;
    bool SimulationInputSuppressed = false;
    bool SimulationPaused = false;
    bool InRenderSync = false;

    std::unordered_map<u64, CachedObjectTransform> PrevObjectTransforms;
    std::unordered_map<u64, std::vector<core::Mat4>> PrevEntityBonePalettes;
    std::unordered_map<u64, std::vector<anim::ActiveMorphWeightEntry>> PrevEntityMorphWeights;
    std::array<std::vector<StageCallbackEntry>, static_cast<usize>(FrameStage::Count)> StageCallbacks{};
    std::vector<BoundaryHookEntry> BoundaryHooks;
    u64 NextCallbackId = 1;
    bool InBoundaryHook = false;
    bool Initialized = false;
};

}  // namespace plana::runtime
