#pragma once

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/EngineRates.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/platform/Platform.h"
#include "plana/render/Renderer.h"
#include "plana/render_extract/RenderExtract.h"
#include "plana/runtime/FrameHistory.h"
#include "plana/runtime/GameProjectConfig.h"
#include "plana/runtime/InputTickLog.h"
#include "plana/world/Entity.h"
#include "plana/world/SystemScheduler.h"

namespace plana::core {
class JobSystem;
class LogHistory;
}  // namespace plana::core

namespace plana::platform {
class VirtualFileSystem;
class InputActionMap;
struct ResolvedInputActions;
}  // namespace plana::platform

namespace plana::asset {
class AssetManager;
}  // namespace plana::asset

namespace plana::world {
class World;
class SceneEditSet;
struct PrefabPatchBack;
struct GlobalTransformComponent;
struct TransformComponent;
struct FreeFlyCameraComponent;
struct DepthOfFieldComponent;
}  // namespace plana::world

namespace plana::physics {
class PhysicsWorld;
}  // namespace plana::physics

namespace plana::gameplay {
class IGameModule;
struct SaveGameContents;
}  // namespace plana::gameplay

namespace plana::audio {
class AudioEngine;
}  // namespace plana::audio

namespace plana::anim {
class AnimationEngine;
}  // namespace plana::anim

namespace plana::ui {
class UiWorld;
struct UiInput;
}  // namespace plana::ui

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

struct FrameContext {
    u64 FrameIndex = 0;
    u64 SimTick = 0;
    f64 FixedDeltaSec = core::DefaultFixedTickSec;
    f64 FrameDeltaSec = 0.0;
    f64 InterpolationAlpha = 0.0;
    u64 RandomSeed = 0;
    platform::InputFrame Input{};
};

inline constexpr u64 DefaultRandomSeed = 0x504C414E415F4D30ULL;

struct RuntimeConfig {
    std::string InstanceName = "plana-0";
    std::string UiLanguage;
    bool UiPseudoLocalized = false;
    RuntimeMode Mode = RuntimeMode::Headless;
    GraphicsMode Graphics = GraphicsMode::Auto;
    bool EnableGpuValidation = true;
    bool EnableVSync = true;
    platform::WindowDescription Window{};
    GameProjectConfig Project{};
    u32 MaxTicksPerFrame = 8;
    u64 RandomSeed = DefaultRandomSeed;
    u32 WorkerThreads = 0;
    u64 MaxFrames = 0;
    u64 TimingWarmupFrames = 0;
    bool DeterministicClock = true;
    f64 DeterministicFrameDeltaSec = 0.0;

    [[nodiscard]] f64 GetFixedTimestepSec() const noexcept {
        return Project.GetFixedTimestepSec();
    }
    [[nodiscard]] f64 GetDeterministicFrameSec() const noexcept {
        return DeterministicFrameDeltaSec > 0.0 ? DeterministicFrameDeltaSec : GetFixedTimestepSec();
    }
    bool EnableFrameReadback = false;
    bool EnableAudioDevice = true;
    u32 AudioDeviceRingFrames = 9600;

    std::string ContentRootDirectory;
    std::string GameContentRootDirectory;
    std::vector<std::string> AssetManifestPaths{"cooked/asset_manifest.json", "game://cooked/asset_manifest.json"};
    std::string InitialScenePath;
    std::string InitialUiScreenPath;
    std::string CaptureDirectory;
    std::string SaveDirectory;
    bool AllowPhysicalPaths = true;
    bool EnableHotReload = true;
    std::optional<u32> HotReloadPollIntervalMs;
    std::optional<bool> EnableShaderHotReload{};
    // Slang shader source directory; empty finds the engine's own (Renderer ResolveShaderDirectory).
    std::string ShaderSearchDirectory{};
    bool EnableAgentIpc = false;
    u16 AgentIpcPort = 0;

    gameplay::IGameModule* GameModule = nullptr;
};

inline constexpr i64 CaptureMetadataVersion = 2;

struct StageTimingStats {
    f64 LastMs = 0.0;
    f64 TotalMs = 0.0;
    f64 AverageMs = 0.0;
    f64 MaxMs = 0.0;
};

struct RuntimeStats {
    u64 FramesExecuted = 0;
    u64 TimedFrames = 0;
    u64 SimTicksExecuted = 0;
    f64 LastFrameTimeMs = 0.0;
    f64 TotalWallTimeMs = 0.0;
    f64 AverageFrameTimeMs = 0.0;
    f64 MaxFrameTimeMs = 0.0;
    u64 LongFrames = 0;
    u32 LastFrameTicks = 0;
    u32 MaxFrameTicks = 0;
    f64 LastTickTimeMs = 0.0;
    f64 AverageTickTimeMs = 0.0;
    f64 MaxTickTimeMs = 0.0;
    u64 TimedTicks = 0;
    f64 TotalTickTimeMs = 0.0;
    f64 DroppedSimTimeSec = 0.0;
    u64 FramesWithDroppedSimTime = 0;
    u64 HotReloadEventsApplied = 0;
    u64 ShaderHotReloadsApplied = 0;
    std::array<StageTimingStats, world::StageCount<world::SystemStage>> StageTimings{};
};

struct PerformanceSnapshotOptions {
    bool ResetPeaks = false;
    // How many systems the snapshot lists, by total time spent; 0 lists every system.
    u32 TopSystems = 5;
};

// The game time a rewind can go back over: from the moment the scene started running to the latest moment played.
struct RewindTimeline {
    f64 LengthSec = 0.0;
    f64 CurrentSec = 0.0;
    // A rewind is replaying its ticks; the simulation shows CurrentSec once it pauses again.
    bool Seeking = false;
};

// Something done from outside during the play a rewind goes back over: a tuning change or a request the replay makes
// again, or a change it cannot repeat (a scene edit, a hot reload).
struct RecordedChange {
    f64 TimeSec = 0.0;
    std::string Label;
};

// What the play a rewind goes back over holds, for a timeline to draw: the held inputs and the outside changes.
struct RecordedPlay {
    f64 LengthSec = 0.0;
    std::vector<InputActionSpan> Inputs;
    std::vector<RecordedChange> Changes;
};

// One system's run times, as Runtime::GetSystemsByTotalTime lists them.
struct SystemTimingInfo {
    std::string_view Name;
    world::SystemStage Stage = world::SystemStage::Input;
    world::SystemTiming Timing{};
};

enum class FrameHookPoint : u8 {
    BeforeTicks,
    BeforeRender,
};
using FrameHook = std::function<void(const FrameContext&)>;
using FrameBoundaryHook = std::function<void()>;

struct ViewerCameraInfo {
    bool Enabled = false;
    bool Placed = false;
    core::WorldPosition64 Position{0.0, 0.0, 0.0};
    core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
};

class Runtime {
public:
    Runtime();
    ~Runtime();

    static void RegisterEngineComponents(world::World& TargetWorld);

    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;

    [[nodiscard]] core::Result<void> Initialize(const RuntimeConfig& InConfig);
    void Shutdown();

    [[nodiscard]] bool IsInitialized() const noexcept;
    [[nodiscard]] bool IsGraphicsActive() const noexcept;

    u64 RegisterFrameHook(FrameHookPoint Point, FrameHook Hook);
    void UnregisterFrameHook(u64 HookId);
    u64 RegisterFrameBoundaryHook(FrameBoundaryHook Hook);
    void UnregisterFrameBoundaryHook(u64 HookId);

    void SetFreeCameraEnabled(bool Enabled) noexcept;

    void SetViewerCameraEnabled(bool Enabled) noexcept;
    [[nodiscard]] ViewerCameraInfo GetViewerCameraInfo() const noexcept;
    // Keeps the viewer camera's direction and moves it back until a sphere around Center fills the view (Editor F).
    void FocusViewerCamera(const core::WorldPosition64& Center, f32 RadiusM) noexcept;

    void SetSimulationInputSuppressed(bool Suppressed) noexcept;

    [[nodiscard]] bool SubmitPlayerInput(u32 Slot, const platform::ResolvedInputActions& Actions);

    void SetSimulationPaused(bool Paused) noexcept;
    [[nodiscard]] bool IsSimulationPaused() const noexcept;
    [[nodiscard]] bool IsGamePaused() const noexcept;
    void RequestSimulationStep(u32 Ticks = 1) noexcept;
    [[nodiscard]] u32 GetPendingSimulationSteps() const noexcept;
    static constexpr f64 MinPlaySpeed = 0.05;
    static constexpr f64 MaxPlaySpeed = 4.0;
    void SetPlaySpeed(f64 Speed) noexcept;
    [[nodiscard]] f64 GetPlaySpeed() const noexcept;
    [[nodiscard]] const core::LogHistory& GetLogHistory() const noexcept;

    [[nodiscard]] core::Result<void> LoadScene(std::string_view LogicalOrPhysicalPath);
    [[nodiscard]] core::Result<void> SaveScene(
        std::string_view LogicalOrPhysicalPath,
        std::vector<core::Uuid>* OutSkipped = nullptr,
        std::vector<world::PrefabPatchBack>* OutPrefabs = nullptr
    );
    [[nodiscard]] world::SceneEditSet& GetSceneEdits() noexcept;
    [[nodiscard]] const world::SceneEditSet& GetSceneEdits() const noexcept;
    // Grows each time a scene is loaded, reloaded or cleared: entities remembered from before are another scene's.
    [[nodiscard]] u64 GetSceneGeneration() const noexcept;
    [[nodiscard]] core::Result<std::string> CookNavigation();
    [[nodiscard]] const std::string& GetLoadedScenePath() const noexcept;
    [[nodiscard]] core::Result<void> WriteFastRestart(std::string_view LogicalOrPhysicalPath) const;
    [[nodiscard]] core::Result<std::vector<std::string>> LoadFastRestart(std::string_view LogicalOrPhysicalPath);
    // Fast Restart inside this process: saves the running game, throws the whole world and every system away, makes
    // them again (engine and game module types, resources, tunings, systems) and loads the save back. Window, GPU and
    // assets stay. Returns what the save held that the new types no longer have. Call it between frames.
    [[nodiscard]] core::Result<std::vector<std::string>> RebuildWorld();
    // RebuildWorld with Module's code from here on. On success nothing of the old module is in use any more. After an
    // error TryGetGameModule says which module runs: the old one when the running game could not be saved.
    [[nodiscard]] core::Result<std::vector<std::string>> SwapGameModule(gameplay::IGameModule* Module);
    void ClearWorldScene(std::string_view NewSceneName = "empty");

    u32 PollHotReload();
    void RequestFullReload() noexcept;
    u32 PollShaderHotReload();

    [[nodiscard]] render::RenderScene BuildWorldRenderScene(const render_extract::RenderExtractOptions& Options = {});

    [[nodiscard]] bool RenderAndCaptureOffscreen(render::ImageRgba8& OutImage, bool WaitForAssets = true);

    [[nodiscard]] bool StepFrame();

    u64 StepFrames(u64 FrameCount);

    RuntimeStats Run();

    [[nodiscard]] core::JobSystem& GetJobSystem() noexcept;
    [[nodiscard]] const core::JobSystem& GetJobSystem() const noexcept;

    [[nodiscard]] platform::Platform& GetPlatform() noexcept;
    [[nodiscard]] const platform::Platform& GetPlatform() const noexcept;

    [[nodiscard]] platform::VirtualFileSystem& GetVfs() noexcept;
    [[nodiscard]] const platform::VirtualFileSystem& GetVfs() const noexcept;

    [[nodiscard]] asset::AssetManager& GetAssetManager() noexcept;
    [[nodiscard]] const asset::AssetManager& GetAssetManager() const noexcept;

    [[nodiscard]] world::World& GetWorld() noexcept;
    [[nodiscard]] const world::World& GetWorld() const noexcept;

    [[nodiscard]] core::Result<core::Json> PatchTuning(std::string_view Domain, const core::Json& Patch);
    [[nodiscard]] core::Result<void> ReplaceTuning(std::string_view Domain, const core::Json& FileJson);
    // Sends a request from outside the simulation (agent tools) by its type name; a recording repeats it at its tick.
    [[nodiscard]] core::Result<void> SendRequestJson(std::string_view TypeName, const core::Json& Fields);

    void SetMaterialOverrides(std::shared_ptr<const render::MaterialOverrideMap> Overrides) noexcept;
    [[nodiscard]] std::shared_ptr<const render::MaterialOverrideMap> GetMaterialOverrides() const noexcept;

    [[nodiscard]] gameplay::IGameModule* TryGetGameModule() const noexcept;
    [[nodiscard]] bool IsSceneGameModuleMismatched() const noexcept;

    [[nodiscard]] const platform::InputActionMap& GetInputActionMap() const noexcept;

    [[nodiscard]] physics::PhysicsWorld& GetPhysicsWorld() noexcept;
    [[nodiscard]] const physics::PhysicsWorld& GetPhysicsWorld() const noexcept;

    [[nodiscard]] anim::AnimationEngine& GetAnimationEngine() noexcept;
    [[nodiscard]] const anim::AnimationEngine& GetAnimationEngine() const noexcept;

    [[nodiscard]] audio::AudioEngine& GetAudioEngine() noexcept;
    [[nodiscard]] const audio::AudioEngine& GetAudioEngine() const noexcept;

    [[nodiscard]] world::SystemScheduler& GetSystemScheduler() noexcept;
    [[nodiscard]] const world::SystemScheduler& GetSystemScheduler() const noexcept;

    [[nodiscard]] render::Renderer* TryGetRenderer() noexcept;
    [[nodiscard]] const render::Renderer* TryGetRenderer() const noexcept;
    [[nodiscard]] ui::UiWorld* TryGetUi() noexcept;
    [[nodiscard]] const world::World* TryGetUiWorld() const noexcept;
    [[nodiscard]] core::Result<void> LoadUiScreen(std::string_view Path);

    [[nodiscard]] const RuntimeConfig& GetConfig() const noexcept;
    [[nodiscard]] const RuntimeStats& GetStats() const noexcept;

    [[nodiscard]] const FrameHistory& GetFrameHistory() const noexcept;
    // Systems that have run, most total time first; Count 0 lists all. Names stay valid until a system is removed.
    [[nodiscard]] std::vector<SystemTimingInfo> GetSystemsByTotalTime(u32 Count) const;
    [[nodiscard]] core::Json CapturePerformanceSnapshot(const PerformanceSnapshotOptions& Options = {});
    [[nodiscard]] core::Json BuildCaptureMetadata();
    [[nodiscard]] core::Result<core::Json> BuildInputRecording();
    [[nodiscard]] core::Result<core::Json> StartReplay(const core::Json& Recording, f64 WatchLastSec);
    void StopReplay() noexcept;
    [[nodiscard]] bool IsReplayActive() const noexcept;
    [[nodiscard]] core::Json InspectReplay() const;
    // Rewind (ARCHITECTURE 3.7): puts the simulation back at an earlier game time of this scene's play by loading its
    // start again and replaying the recorded input up to that moment over the next frames, then pauses. The moments
    // after it stay reachable until a tick that moves game time runs again.
    [[nodiscard]] core::Result<core::Json> RewindTo(f64 SimTimeSec);
    [[nodiscard]] RewindTimeline GetRewindTimeline() const;
    // Play and Stop (ARCHITECTURE 3.7, Edit/Play split): play starts with the first tick that moves game time after a
    // scene is opened, and stays started through pauses, rewinds and scenes the game loads itself.
    [[nodiscard]] bool HasPlayStarted() const noexcept;
    // Puts back the world play began in and pauses: the scene file play started in, with every unsaved scene edit,
    // those made while playing included. What the simulation changed (movement, spawns, game state) is gone. Returns
    // stopped false while the scene is still being edited.
    [[nodiscard]] core::Result<core::Json> StopPlay();
    [[nodiscard]] RecordedPlay DescribeRecordedPlay() const;
    [[nodiscard]] std::string ComputeSimulationStateHash() const;

    [[nodiscard]] f64 GetLongFrameThresholdMs() const noexcept;
    [[nodiscard]] core::Json Inspect() const;
    [[nodiscard]] static std::span<const std::string_view> GetEngineStateNames() noexcept;
    [[nodiscard]] bool InspectEngineState(std::string_view Name, core::Json& OutResult) const;
    [[nodiscard]] core::Json InspectEntityEngineState(world::EntityId Entity) const;
    // Changes a live entity's components between ticks as an edit (agent tools, Editor, agent undo): patches
    // Components (FieldFilter as World::ApplyEntityComponentsJson), refreshes the world transforms, and turns a new
    // Transform of a body physics moves into a teleport. The caller records the edit (scene edits, undo).
    [[nodiscard]] core::Result<void> EditEntityComponents(
        world::EntityId Entity,
        const core::Json& Components,
        core::FieldFilter Filter = core::FieldFilter::Editable
    );

private:
    // What Initialize has started so far; TearDown stops only these. Shutdown passes every one.
    struct StartedServices {
        bool VfsUp = false;
        bool JobsUp = false;
        bool AssetsUp = false;
        bool PhysicsUp = false;
        bool AudioUp = false;
        bool PlatformUp = false;
    };
    void TearDown(const StartedServices& Started);
    // Initialize's steps, in order.
    [[nodiscard]] core::Result<void> StartFileServices(StartedServices& Started);
    [[nodiscard]] core::Result<void> StartSimulationServices(StartedServices& Started);
    void LoadTuningConfigs();
    [[nodiscard]] core::Result<void> StartGraphics();
    [[nodiscard]] core::Result<void> StartUi();
    [[nodiscard]] core::Result<void> LoadInitialContent();
    [[nodiscard]] core::Result<void> RegisterEngineSystems();
    [[nodiscard]] core::Result<void> PrepareWorld();
    [[nodiscard]] core::Result<core::Json> SaveFastRestart() const;
    [[nodiscard]] core::Result<std::vector<std::string>> RestoreFastRestart(core::Json Root, std::string_view Source);
    void HandleUiInput(platform::InputFrame& Input);
    void SetUiTextInput(bool Editing, core::Vec2 AreaMinPixels, core::Vec2 AreaSizePixels);
    void RunUiFrame(f64 DeltaSec);
    void CheckSceneGameModuleRequirement();
    void RefreshWatchedSceneAfterWrite(std::string_view LogicalOrPhysicalPath);
    void WatchShaderSources();
    void RunFrameHooks(FrameHookPoint Point, const FrameContext& Context);

    struct FrameClock;
    struct StageTimes;
    struct TickPace;
    struct TickTime;
    struct FixedTicksResult;
    [[nodiscard]] bool RunBoundaryHooks();
    [[nodiscard]] FrameClock AdvanceFrameClock();
    [[nodiscard]] std::optional<FrameContext> BeginFrame(const FrameClock& Clock, StageTimes& Stages);
    void PollHotReloadIfDue();
    void LatchViewerFrameInput(platform::InputFrame& Input, const FrameClock& Clock);
    void LatchFrameInput(platform::InputFrame& Input, const FrameClock& Clock);
    [[nodiscard]] std::optional<FixedTicksResult> RunFixedTicks(
        FrameContext& Context,
        const FrameClock& Clock,
        StageTimes& Stages
    );
    [[nodiscard]] std::optional<f64> RunFixedTick(
        FrameContext& Context,
        const FrameClock& Clock,
        const TickPace& Pace,
        u32 TickOffset,
        StageTimes& Stages
    );
    [[nodiscard]] platform::ResolvedInputActions ResolveTickInput(
        platform::InputFrame& Input,
        const FrameClock& Clock,
        const TickPace& Pace,
        u32 TickOffset,
        TickTime& InOutTime
    );
    void PublishTickResources(
        u64 Tick,
        const FrameClock& Clock,
        const TickPace& Pace,
        const TickTime& Time,
        platform::ResolvedInputActions&& TickInput
    );
    [[nodiscard]] bool RunFixedTickStages(StageTimes& Stages);
    [[nodiscard]] bool RunSystemStage(world::SystemStage Stage, world::SystemContext& Context);
    [[nodiscard]] bool RunAnimationWithoutTick(bool WaitForAssets);
    void TakeTickEndRequests();
    void DropUntakenRequests(u64 Tick);
    void ApplyPendingSaveGame();
    void LoadPlayerSettings();
    void WritePlayerSettingsIfChanged();
    [[nodiscard]] core::Result<void> WriteSaveSlot(core::StringId Slot);
    [[nodiscard]] core::Result<void> LoadSaveSlot(core::StringId Slot);
    void ApplyPendingSceneLoad();
    void ApplyPendingUiScreens();
    void ResetRuntimeSession();
    [[nodiscard]] core::Result<core::Json> ReadUiScreenFile(std::string_view Path);
    void SetRenderInterpolation(FrameContext& Context, const FrameClock& Clock, const FixedTicksResult& Ticks);
    void UpdateDrawnCameraInput(const platform::InputFrame& Input, f64 InterpolationAlpha);
    [[nodiscard]] bool FreeFlyMovesPerFrame() const noexcept;
    [[nodiscard]] bool RunFrameStages(const FrameContext& Context, StageTimes& Stages);
    void RecordFrameStats(f64 FrameWallMs, const FrameClock& Clock, const StageTimes& Stages);
    [[nodiscard]] FrameSample MakeFrameSample(f64 FrameWallMs, const StageTimes& Stages) const;

    void RecordStageDuration(world::SystemStage Stage, f64 DurationMs, bool IsTimedFrame) noexcept;
    [[nodiscard]] core::Json BuildCpuStageTimingsJson() const;
    [[nodiscard]] core::Json BuildTickStatsJson() const;
    [[nodiscard]] core::Json BuildGpuTimingsJson() const;
    [[nodiscard]] core::Json BuildSystemTimingsJson(u32 TopSystems) const;
    [[nodiscard]] core::Json BuildSlowestRecentFrameJson() const;
    void RecordTickDuration(f64 TickMs, bool IsTimedFrame) noexcept;
    void RecordDroppedSimTime(f64 DroppedSec);
    world::EntityId UpdateActiveCamera();
    [[nodiscard]] bool IsTimeHeld() const noexcept;
    [[nodiscard]] f64 ComputeInterpolationAlpha(f64 StepperAlpha, bool DeterministicClock) const noexcept;
    void ApplyFreeCameraInput(const platform::InputFrame& Input, f64 DeltaSec);
    struct FreeFlightTarget {
        world::TransformComponent* Transform = nullptr;
        const world::FreeFlyCameraComponent* Controls = nullptr;
    };
    [[nodiscard]] FreeFlightTarget FindFreeFlightTarget();
    void UpdateMouseLock(platform::InputFrame& Input);

    [[nodiscard]] core::Result<void> LoadSceneFile(
        std::string_view LogicalOrPhysicalPath,
        const gameplay::SaveGameContents* Save
    );
    [[nodiscard]] core::Result<void> LoadSceneJson(
        std::string_view LogicalPath,
        const core::Json& Root,
        std::string Text,
        const gameplay::SaveGameContents* Save = nullptr
    );
    void BeginInputRecording();
    [[nodiscard]] core::Result<core::Json> StartReplayOf(
        const core::Json& Recording,
        f64 WatchLastSec,
        std::optional<f64> RewindToSec
    );
    [[nodiscard]] bool HasRewindTimeline() const noexcept;
    void RecordTickInput(const platform::ResolvedInputActions& Actions, f64 SimDeltaSec);
    void RecordRepeatedChange(core::Json Change);
    [[nodiscard]] u32 GetReplayTicksThisFrame(u32 SteppedTicks) const noexcept;
    [[nodiscard]] bool IsReplayCatchingUp() const noexcept;
    void ReadReplayTick(platform::ResolvedInputActions& InOutActions, f64& OutSimDeltaSec);
    void FinishReplayIfDone();

    struct Impl;
    std::unique_ptr<Impl> Self;
};

// Moves the text typed and the edit keys pressed since the last call into Input, for a UiWorld's text field (the game
// UI's, or the Editor's own).
void TakeUiTextInput(platform::Platform& Platform, ui::UiInput& Input);

}  // namespace plana::runtime
