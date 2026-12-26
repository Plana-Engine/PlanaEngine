#pragma once

#include <array>
#include <functional>
#include <map>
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
#include "plana/runtime/ContentCheck.h"
#include "plana/runtime/FrameHistory.h"
#include "plana/runtime/GameProjectConfig.h"
#include "plana/runtime/InputTickLog.h"
#include "plana/runtime/SequenceFormat.h"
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
struct TuningSlot;
}  // namespace plana::world

namespace plana::physics {
class PhysicsWorld;
}  // namespace plana::physics

namespace plana::gameplay {
class IGameModule;
struct PlayerInputs;
struct SaveGameContents;
struct SaveSlotItem;
struct SaveSlotResultMessage;
struct UiActionRequest;
enum class SaveSlotOperation : u8;
}  // namespace plana::gameplay

namespace plana::audio {
class AudioEngine;
}  // namespace plana::audio

namespace plana::anim {
class AnimationEngine;
}  // namespace plana::anim

namespace plana::ui {
class UiWorld;
struct UiImageInfo;
struct UiInput;
struct UiInputUse;
}  // namespace plana::ui

namespace plana::runtime {

enum class RuntimeMode : u8 {
    Headless = 0,
    Window = 1,
};

// Replay and rewind need the recorded input; keyframes make a rewind start near its time, not at the scene start.
enum class InputRecordingMode : u8 {
    Off,
    InputOnly,
    InputAndKeyframes,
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
    platform::InputFrame Input{};
};

// A particle effect file's JSON as it plays now, with the changes that are not saved yet.
struct ParticleEffectState {
    core::Json Root;
    bool Unsaved = false;
    std::vector<std::string> HiddenEmitters;
};

inline constexpr u64 DefaultRandomSeed = 0x504C414E415F4D30ULL;

enum class GameQuitMode : u8 {
    EndProgram,
    StopPlay,
};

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
    // nullopt: a new one at the start and at every Stop, so each play differs.
    std::optional<u64> RandomSeed = DefaultRandomSeed;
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
    // An Editor opens an empty world, so the person can pick or repair a scene; a game does not start.
    bool StartEmptyWithoutInitialScene = false;
    std::string InitialUiScreenPath;
    std::string CaptureDirectory;
    std::string SaveDirectory;
    bool AllowPhysicalPaths = true;
    bool EnableHotReload = true;
    InputRecordingMode InputRecording = InputRecordingMode::InputAndKeyframes;
    GameQuitMode GameQuit = GameQuitMode::EndProgram;
    std::optional<u32> HotReloadPollIntervalMs;
    std::optional<bool> EnableShaderHotReload{};
    std::optional<bool> EnableAssetRecook{};
    std::string ShaderSearchDirectory{};
    bool EnableAgentIpc = false;
    u16 AgentIpcPort = 0;
};

inline constexpr i64 CaptureMetadataVersion = 2;

struct StageTimingStats {
    f64 LastMs = 0.0;
    f64 TotalMs = 0.0;
    f64 AverageMs = 0.0;
    f64 MaxMs = 0.0;
};

enum class FrameEnd : u8 {
    Continue,
    Quit,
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
    u32 TopSystems = 5;
};

struct PlayRecording;
struct RecordedStart;
struct RepeatedChange;

struct RewindTimeline {
    f64 LengthSec = 0.0;
    f64 CurrentSec = 0.0;
    bool Seeking = false;
};

struct RecordedChange {
    f64 TimeSec = 0.0;
    std::string Label;
};

struct RecordedPlay {
    f64 LengthSec = 0.0;
    std::vector<InputActionSpan> Inputs;
    std::vector<RecordedChange> Changes;
};

// A cutscene shown while editing: Player's sequence at TimeSec, over a world where nothing else moves.
struct SequencePreview {
    core::Uuid Player;
    f64 TimeSec = 0.0;
    bool Playing = false;
};

struct SequenceTrackSpan {
    f64 StartSec = 0.0;
    f64 EndSec = 0.0;
    std::string Label;
};

// Spans: one per shot (from cut to cut) for the camera, otherwise the clip or the sound.
struct SequenceTrackInfo {
    core::StringId Name;
    SequenceTrackType Type = SequenceTrackType::Animation;
    std::vector<SequenceTrackSpan> Spans;
};

struct SequenceInfo {
    f64 LengthSec = 0.0;
    std::vector<SequenceTrackInfo> Tracks;
};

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
using FrameImageHook = std::function<void(const render::ImageRgba8& Image)>;

struct ViewerCameraInfo {
    bool Enabled = false;
    bool Placed = false;
    core::WorldPosition64 Position{0.0, 0.0, 0.0};
    core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
};

// Where the game's view is drawn, in fractions of the window.
struct GameViewArea {
    core::Vec2 Min{0.0f, 0.0f};
    core::Vec2 Size{1.0f, 1.0f};
};

// A scene file (empty path: none) and the edits it does not have yet.
struct UnsavedScene {
    std::string Path;
    const world::SceneEditSet& Edits;
};

class Runtime {
public:
    Runtime();
    ~Runtime();

    static void RegisterEngineComponents(world::World& TargetWorld);

    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;

    [[nodiscard]] core::Result<void> Initialize(
        const RuntimeConfig& Config,
        gameplay::IGameModule* GameModule = nullptr
    );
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
    void PlaceViewerCamera(const core::WorldPosition64& Position, const core::Quat& Rotation) noexcept;
    void FocusViewerCamera(const core::WorldPosition64& Center, f32 RadiusM) noexcept;
    void ZoomViewerCamera(f32 WheelSteps) noexcept;
    void ScaleViewerCameraSpeed(f32 WheelSteps) noexcept;
    void PanViewerCamera(core::Vec2 MousePixels) noexcept;
    void OrbitViewerCamera(const core::WorldPosition64& Pivot, core::Vec2 MousePixels) noexcept;

    void SetSimulationInputSuppressed(bool Suppressed) noexcept;
    // The input_bindings context the first player's input is read in.
    [[nodiscard]] core::StringId GetInputContext() const;

    // For a tool that draws the game in part of its window; empty while it shows no game view.
    void SetGameViewArea(const std::optional<GameViewArea>& Area) noexcept;
    // The InputFrame::PointerPosition over this pixel of the game's view.
    [[nodiscard]] core::Vec2 GameViewToWindow(core::Vec2 ViewPixels) const noexcept;

    [[nodiscard]] bool SubmitPlayerInput(u32 Slot, const platform::ResolvedInputActions& Actions);

    void SetSimulationPaused(bool Paused) noexcept;
    [[nodiscard]] bool IsSimulationPaused() const noexcept;
    [[nodiscard]] bool IsGamePaused() const noexcept;
    void RequestSimulationStep(u32 Ticks = 1) noexcept;
    void DropSimulationSteps() noexcept;
    [[nodiscard]] u32 GetPendingSimulationSteps() const noexcept;
    static constexpr f64 MinPlaySpeed = 0.05;
    static constexpr f64 MaxPlaySpeed = 4.0;
    void SetPlaySpeed(f64 Speed) noexcept;
    [[nodiscard]] f64 GetPlaySpeed() const noexcept;
    [[nodiscard]] const core::LogHistory& GetLogHistory() const noexcept;
    // Why each file that is broken or gone is not in use as it is, by path; a file leaves once it loads.
    [[nodiscard]] const std::map<std::string, std::string>& GetFileProblems() const noexcept;

    [[nodiscard]] core::Result<void> LoadScene(std::string_view LogicalOrPhysicalPath);
    // Loads the scene with these edits on it, still unsaved; gives the edited entities the file no longer has.
    [[nodiscard]] core::Result<std::vector<core::Uuid>> LoadSceneWithEdits(
        std::string_view LogicalPath,
        world::SceneEditSet Edits
    );
    [[nodiscard]] core::Result<void> SaveScene(
        std::string_view LogicalOrPhysicalPath,
        std::vector<core::Uuid>* OutSkipped = nullptr,
        std::vector<world::PrefabPatchBack>* OutPrefabs = nullptr,
        std::span<const core::Uuid> OnlyEntities = {}
    );
    // The scene as its file has it now, without the unsaved edits; empty when no file is loaded.
    [[nodiscard]] core::Result<void> ReadSavedScene(world::World& Out) const;
    // OnlyEntities and the edits SaveScene has to save with them.
    [[nodiscard]] core::Result<std::vector<core::Uuid>> ListSavedWith(std::span<const core::Uuid> OnlyEntities) const;
    [[nodiscard]] world::SceneEditSet& GetSceneEdits() noexcept;
    [[nodiscard]] const world::SceneEditSet& GetSceneEdits() const noexcept;
    // Goes from the open scene's edits to these: the world gets only what differs, so what the game did stays.
    [[nodiscard]] core::Result<void> ChangeSceneEditsTo(const world::SceneEditSet& Edits);
    // The edits of the scene Stop returns to, while the game has another scene loaded.
    [[nodiscard]] const world::SceneEditSet* TryGetEditsOfLeftScene() const noexcept;
    // The open scene goes on in the file it was just saved to under another name.
    void ContinueSceneIn(std::string_view LogicalPath, std::span<const core::Uuid> Unsaved);
    // Two when the game went on to another scene than Play began in and both have edits; the one Stop returns to first.
    [[nodiscard]] std::vector<UnsavedScene> ListUnsavedScenes() const;
    [[nodiscard]] u64 GetSceneGeneration() const noexcept;
    [[nodiscard]] core::Result<std::string> CookNavigation();
    [[nodiscard]] const std::string& GetLoadedScenePath() const noexcept;
    // LoadScene also opens a prefab file by itself, on a preview stage no save keeps: its root entity, or an invalid id
    // while a scene is loaded.
    [[nodiscard]] world::EntityId FindOpenPrefabRoot() const;
    // Takes the new content of a prefab over into its live instances.
    [[nodiscard]] core::Result<void> ReloadPrefab(const core::PrefabPath& Path, const core::Json& Root);
    // LoadScene opens a particle effect the same way: it plays on the preview stage and SaveScene writes its values.
    // Empty while something else is loaded.
    [[nodiscard]] std::string FindOpenParticleEffect() const;
    // A prefab or an effect is open by itself, so the entities spawned at runtime are only its stage.
    [[nodiscard]] bool IsPreviewStageShown() const {
        return FindOpenPrefabRoot().IsValid() || !FindOpenParticleEffect().empty();
    }
    // Any effect file can be changed live: every place that plays it shows the change at once, and only
    // SaveParticleEffect writes it.
    [[nodiscard]] core::Result<ParticleEffectState> ReadParticleEffect(std::string_view Path) const;
    [[nodiscard]] core::Result<void> EditParticleEffect(std::string_view Path, const core::Json& Root);
    // The patch is keyed by emitter name and module type, as KeyParticleEffectByName gives it.
    [[nodiscard]] core::Result<void> PatchParticleEffect(std::string_view Path, const core::Json& Patch);
    // Takes back the edit that turned Before into After, keeping what was changed since.
    [[nodiscard]] core::Result<void> RevertParticleEffectEdit(
        std::string_view Path,
        const core::Json& Before,
        const core::Json& After
    );
    [[nodiscard]] core::Result<void> SaveParticleEffect(std::string_view Path, std::string_view TargetPath);
    [[nodiscard]] core::Result<void> ResetParticleEffect(std::string_view Path);
    [[nodiscard]] std::vector<std::string> ListUnsavedParticleEffects() const;
    // File path -> the effect as edited, and back; gives what could not be edited again.
    [[nodiscard]] core::Json DescribeUnsavedParticleEffects() const;
    [[nodiscard]] std::vector<std::string> RestoreUnsavedParticleEffects(const core::Json& Effects);
    [[nodiscard]] core::Result<void> HideParticleEmitters(std::string_view Path, const std::vector<std::string>& Names);
    void RestartParticleEffects();
    [[nodiscard]] static core::Json DescribeParticleEffectValues();
    [[nodiscard]] static core::Json KeyParticleEffectByName(const core::Json& Root);
    [[nodiscard]] core::Result<void> WriteFastRestart(std::string_view LogicalOrPhysicalPath) const;
    [[nodiscard]] core::Result<std::vector<std::string>> LoadFastRestart(std::string_view LogicalOrPhysicalPath);
    [[nodiscard]] core::Result<std::vector<std::string>> RebuildWorld();
    [[nodiscard]] core::Result<std::vector<std::string>> SwapGameModule(gameplay::IGameModule* Module);
    void ClearWorldScene(std::string_view NewSceneName = "empty");

    u32 PollHotReload();
    void RequestFullReload() noexcept;
    // Loads a cooked asset manifest, swapping the assets it changes, and watches it from then on.
    [[nodiscard]] core::Result<void> LoadAssetManifest(std::string_view LogicalPath);
    u32 PollShaderHotReload();

    [[nodiscard]] render::RenderScene BuildWorldRenderScene(const render_extract::RenderExtractOptions& Options = {});

    [[nodiscard]] core::Result<void> RenderAndCaptureOffscreen(
        render::ImageRgba8& OutImage,
        bool WaitForAssets = true,
        render::CaptureSource Source = render::CaptureSource::Window
    );
    // The same moment always gives the same image, whatever was drawn before. RenderAndCaptureOffscreen is the next
    // frame of the live view instead.
    [[nodiscard]] core::Result<void> RenderAndCaptureSettled(render::ImageRgba8& OutImage);
    [[nodiscard]] core::Result<void> RenderAndCaptureFromView(
        render::ImageRgba8& OutImage,
        const world::TransformComponent& View
    );

    // Until StopFrameRecording, every frame moves the game on by exactly FrameSec however long it takes to draw, looks
    // from View when one is given, and hands what the viewport shows to OnImage. In a window no frame takes less than
    // FrameSec, so a person can play the game while it is recorded.
    void StartFrameRecording(
        f64 FrameSec,
        const std::optional<world::TransformComponent>& View,
        FrameImageHook OnImage
    );
    void StopFrameRecording();

    // A failure means the frame did not finish. Its reason is logged once, here.
    [[nodiscard]] core::Result<FrameEnd> StepFrame();

    u64 StepFrames(u64 FrameCount);

    // Runs until the game or the person quits, or MaxFrames is reached. A frame that fails ends it with the reason.
    [[nodiscard]] core::Result<RuntimeStats> Run();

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
    // Writes the tuning to its config file and gives the file's path.
    [[nodiscard]] core::Result<std::string> SaveTuning(std::string_view Domain);
    [[nodiscard]] core::Result<void> ReplaceTuning(std::string_view Domain, const core::Json& FileJson);
    [[nodiscard]] core::Result<void> SendRecordedRequest(std::string_view TypeName, const core::Json& Fields);

    void SetMaterialOverrides(std::shared_ptr<const render::MaterialOverrideMap> Overrides) noexcept;
    [[nodiscard]] std::shared_ptr<const render::MaterialOverrideMap> GetMaterialOverrides() const noexcept;
    // The look a material had when it was last saved to the file it is cooked from.
    void SetSavedMaterialLook(std::string_view MaterialPath, core::Json Look);
    [[nodiscard]] core::Json GetSavedMaterialLook(std::string_view MaterialPath) const;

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
    // Without a renderer it knows the picture's size and has no texture.
    [[nodiscard]] std::optional<ui::UiImageInfo> ResolveUiImage(std::string_view Path);
    // The renderer's target, or the window without one.
    [[nodiscard]] core::Vec2 GetDisplaySizePixels() const noexcept;
    // Reads every JSON file below engine:// and game:// and changes nothing.
    [[nodiscard]] ContentCheck CheckContent() const;

    [[nodiscard]] const RuntimeConfig& GetConfig() const noexcept;
    [[nodiscard]] const RuntimeStats& GetStats() const noexcept;

    [[nodiscard]] const FrameHistory& GetFrameHistory() const noexcept;
    [[nodiscard]] std::vector<SystemTimingInfo> GetSystemsByTotalTime(u32 Count) const;
    [[nodiscard]] core::Json CapturePerformanceSnapshot(const PerformanceSnapshotOptions& Options = {});
    [[nodiscard]] core::Json BuildCaptureMetadata();
    [[nodiscard]] core::Result<core::Json> BuildInputRecording() const;
    [[nodiscard]] core::Result<core::Json> StartReplay(const core::Json& Recording, f64 WatchLastSec);
    void StopReplay() noexcept;
    [[nodiscard]] bool IsReplayActive() const noexcept;
    [[nodiscard]] core::Json InspectReplay() const;
    [[nodiscard]] core::Result<core::Json> RewindTo(f64 SimTimeSec);
    [[nodiscard]] RewindTimeline GetRewindTimeline() const;
    [[nodiscard]] bool HasPlayStarted() const noexcept;
    // The game went on to another scene, whose edits Stop drops.
    [[nodiscard]] bool HasPlayLeftItsScene() const noexcept;
    // Ends a play or a sequence preview.
    [[nodiscard]] core::Result<core::Json> StopPlay();
    // Only while editing. It lasts until StopPlay, a loaded scene, or the first tick of a play: the world is then
    // loaded again without what the preview moved. Without a TimeSec it goes on or pauses where it is; a jump puts
    // hair and cloth back to rest.
    [[nodiscard]] core::Result<void> PreviewSequence(
        const core::Uuid& Player,
        std::optional<f64> TimeSec,
        bool Playing
    );
    [[nodiscard]] std::optional<SequencePreview> GetSequencePreview() const;
    // Empty when Player plays no sequence that loaded. The length grows until its clips and sounds are loaded.
    [[nodiscard]] std::optional<SequenceInfo> DescribeSequence(world::EntityId Player) const;
    [[nodiscard]] RecordedPlay DescribeRecordedPlay() const;
    [[nodiscard]] std::string ComputeSimulationStateHash() const;

    [[nodiscard]] f64 GetLongFrameThresholdMs() const noexcept;
    [[nodiscard]] core::Json Inspect() const;
    [[nodiscard]] static std::span<const std::string_view> GetEngineStateNames() noexcept;
    [[nodiscard]] std::optional<core::Json> InspectEngineState(std::string_view Name) const;
    [[nodiscard]] core::Json InspectEntityEngineState(world::EntityId Entity) const;
    [[nodiscard]] core::Result<void> EditEntityComponents(
        world::EntityId Entity,
        const core::Json& Components,
        core::FieldFilter Filter
    );

private:
    struct StartedServices {
        bool VfsUp = false;
        bool JobsUp = false;
        bool AssetsUp = false;
        bool PhysicsUp = false;
        bool AudioUp = false;
        bool PlatformUp = false;
    };
    void TearDown(const StartedServices& Started);
    [[nodiscard]] core::Result<void> StartFileServices(StartedServices& Started);
    [[nodiscard]] core::Result<void> StartSimulationServices(StartedServices& Started);
    void WatchTuningFiles();
    [[nodiscard]] core::Result<void> StartGraphics();
    [[nodiscard]] core::Result<void> StartUi();
    [[nodiscard]] core::Result<void> LoadInitialContent();
    [[nodiscard]] core::Result<void> RegisterGameAndSystems(
        world::World& TargetWorld,
        world::SystemScheduler& Systems,
        gameplay::IGameModule* Module
    );
    [[nodiscard]] core::Json InspectSelf() const;
    [[nodiscard]] core::Result<void> PrepareWorld();
    // Takes over what a tuning's file now holds and keeps the values that were not saved to it.
    [[nodiscard]] core::Result<void> ReloadTuningFile(const world::TuningSlot& Slot, const core::Json& FileJson);
    [[nodiscard]] core::Result<core::Json> SaveFastRestart() const;
    [[nodiscard]] core::Result<core::Json> ReadLoadedSceneFile() const;
    [[nodiscard]] core::Result<void> TryFastRestartInTrialWorld(gameplay::IGameModule* Module, core::Json Saved);
    [[nodiscard]] core::Result<std::vector<std::string>> RestoreFastRestart(core::Json Root, std::string_view Source);
    void SendUiAction(const gameplay::UiActionRequest& Request);
    void HandleUiInput(platform::InputFrame& Input);
    void UpdateInputPrompts(const platform::InputFrame& Input);
    void SetUiTextInput(const platform::TextInputRequest& Request);
    void RunUiFrame(f64 DeltaSec);
    void CheckSceneGameModuleRequirement();
    // Returns the scene's own entities that hang under another part now.
    [[nodiscard]] core::Result<std::vector<core::Uuid>> WritePrefabFiles(std::vector<world::PrefabPatchBack>& Prefabs);
    [[nodiscard]] bool IsLoadedSceneFile(std::string_view LogicalOrPhysicalPath) const;
    void RefreshWatchedSceneAfterWrite(std::string_view LogicalOrPhysicalPath);
    void WatchShaderSources();
    void WatchAssetSources();
    void UpdateAssetRecook();
    [[nodiscard]] core::Result<void> ReloadLoadedScene(std::string FileText);
    [[nodiscard]] bool ReloadChangedFile(const std::string& Path, const std::string& Text);
    void NoteFileProblem(const std::string& Path, const std::string& Message);
    void ReportReload(std::string_view Kind, const std::string& Path, const core::Result<void>& Loaded);
    // While the scene waits to be played, before every tick; Starts is true for the one that begins the play.
    void PrepareFirstTick(bool Starts);
    void RunFrameHooks(FrameHookPoint Point, const FrameContext& Context);

    struct FrameClock;
    struct StageTimes;
    struct TickPace;
    struct TickTime;
    struct FixedTicksResult;
    [[nodiscard]] core::Result<FrameEnd> RunFrame();
    [[nodiscard]] bool RunBoundaryHooks();
    [[nodiscard]] FrameClock AdvanceFrameClock();
    [[nodiscard]] std::optional<FrameContext> BeginFrame(const FrameClock& Clock, StageTimes& Stages);
    void PollHotReloadIfDue();
    // Input plays the game; Devices is what the person did, which also flies the Editor's camera.
    void LatchViewerFrameInput(
        platform::InputFrame& Input,
        const platform::InputFrame& Devices,
        const FrameClock& Clock
    );
    void LatchFrameInput(platform::InputFrame& Input, const platform::InputFrame& Devices, const FrameClock& Clock);
    void RunCaptureHooksAndUi();
    enum class CaptureUi : u8 {
        Shown,
        Hidden,
    };
    [[nodiscard]] core::Result<void> PrepareCapture(bool WaitForAssets);
    [[nodiscard]] core::Result<void> CaptureDrawnFrame(render::ImageRgba8& OutImage, render::CaptureSource Source);
    [[nodiscard]] core::Result<void> CaptureSettled(
        render::ImageRgba8& OutImage,
        render::RenderScene Still,
        render::RenderScene Shown,
        CaptureUi Ui
    );
    [[nodiscard]] u32 GetTicksThisFrame(u32 ClockTicks) const noexcept;
    [[nodiscard]] core::Result<FixedTicksResult> RunFixedTicks(
        FrameContext& Context,
        const FrameClock& Clock,
        StageTimes& Stages
    );
    void EndPreviewBeforePlay();
    void StopPreviewAtEnd(f64 StepSec);
    void FinishPreviewSeek();
    [[nodiscard]] core::Result<void> RunUndrawnFrameUpdate(u64 FrameIndex, f64 TickSec);
    [[nodiscard]] core::Result<f64> RunFixedTick(
        FrameContext& Context,
        const FrameClock& Clock,
        const TickPace& Pace,
        u32 TickOffset,
        StageTimes& Stages
    );
    [[nodiscard]] gameplay::PlayerInputs ResolveTickInput(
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
        gameplay::PlayerInputs&& TickInputs
    );
    [[nodiscard]] gameplay::PlayerInputs EvaluatePlayerInputs(
        const platform::InputFrame& Input,
        core::Vec2 RigLookDelta
    );
    [[nodiscard]] core::Result<void> RunFixedTickStages(StageTimes& Stages);
    [[nodiscard]] core::Result<void> RunSystemStage(world::SystemStage Stage, world::SystemContext& Context);
    [[nodiscard]] core::Result<void> RerunAnimationStage(bool WaitForAssets);
    void TakeTickEndRequests();
    void DropUntakenRequests(u64 Tick);
    void ApplyPendingSaveGame();
    void LoadPlayerSettings();
    void WritePlayerSettingsIfChanged();
    [[nodiscard]] core::Result<void> WriteSaveSlot(core::StringId Slot);
    [[nodiscard]] core::Result<void> LoadSaveSlot(core::StringId Slot);
    [[nodiscard]] core::Result<void> DeleteSaveSlot(core::StringId Slot);
    [[nodiscard]] std::vector<gameplay::SaveSlotItem> ListSaveSlots() const;
    void NoteSaveSlotResult(
        core::StringId Slot,
        gameplay::SaveSlotOperation Operation,
        const core::Result<void>& Outcome
    );
    void AnswerSaveSlotRequests();
    void SendSaveSlotsUpdate(const gameplay::SaveSlotResultMessage& Result);
    void RepeatSaveSlotAnswers();
    void ApplyPendingSceneLoad();
    void ApplyPendingUiScreens();
    void ApplyPendingGameQuit();
    void SetLocalPlayers(u32 Count);
    [[nodiscard]] core::Result<void> RestoreUiScreens(const std::vector<std::string>& Paths);
    void ResetRuntimeSession();
    [[nodiscard]] core::Result<core::Json> ReadAndWatchUiScreenFile(std::string_view Path);
    void SetRenderInterpolation(FrameContext& Context, const FrameClock& Clock, const FixedTicksResult& Ticks);
    void UpdateDrawnCameraInput(const platform::InputFrame& Input, f64 InterpolationAlpha);
    [[nodiscard]] bool FreeFlyMovesPerFrame() const noexcept;
    [[nodiscard]] core::Result<void> RunFrameStages(const FrameContext& Context, StageTimes& Stages);
    void RecordFrameImage();
    void RecordFrameStats(f64 FrameWallMs, const FrameClock& Clock, const StageTimes& Stages);
    [[nodiscard]] FrameSample MakeFrameSample(f64 FrameWallMs, const StageTimes& Stages) const;

    void RecordStageDuration(world::SystemStage Stage, f64 DurationMs, bool IsTimedFrame) noexcept;
    [[nodiscard]] core::Json BuildCpuStageTimingsJson() const;
    [[nodiscard]] core::Json BuildTickStatsJson() const;
    [[nodiscard]] core::Json BuildGpuTimingsJson() const;
    [[nodiscard]] core::Json BuildMemoryJson() const;
    [[nodiscard]] core::Json BuildSystemTimingsJson(u32 TopSystems) const;
    [[nodiscard]] core::Json BuildSlowestRecentFrameJson() const;
    void RecordTickDuration(f64 TickMs, bool IsTimedFrame) noexcept;
    void RecordDroppedSimTime(f64 DroppedSec);
    world::EntityId UpdateActiveCamera();
    [[nodiscard]] bool IsTimeHeld() const noexcept;
    [[nodiscard]] f64 ComputeInterpolationAlpha(f64 StepperAlpha, bool DeterministicClock) const noexcept;
    void ApplyFreeCameraInput(const platform::InputFrame& Input, f64 DeltaSec);
    void UpdateMouseLock(platform::InputFrame& Input);
    [[nodiscard]] core::Vec2 GetGameViewSizePixels() const noexcept;
    // May lie outside the view, as when a slider is dragged past its edge; empty when the game has no pointer.
    [[nodiscard]] std::optional<core::Vec2> FindPointerInGameView(const platform::InputFrame& Input) const noexcept;
    [[nodiscard]] std::optional<render::CameraData> FindDrawnCamera() const;
    [[nodiscard]] std::optional<platform::PointerState> FindPointer(const platform::InputFrame& Input) const;

    [[nodiscard]] core::Result<void> ReplaceWorldFromSceneFile(
        std::string_view LogicalOrPhysicalPath,
        const gameplay::SaveGameContents* Save
    );
    [[nodiscard]] core::Result<void> ReplaceWorldFromSceneJson(
        std::string_view LogicalPath,
        const core::Json& Root,
        std::string Text,
        const gameplay::SaveGameContents* Save,
        const world::SceneEditSet& InstanceEdits
    );
    struct SceneFileForEdits;
    [[nodiscard]] core::Result<std::vector<core::Uuid>> LoadSceneWithUnsavedEdits(
        std::string_view LogicalPath,
        const gameplay::SaveGameContents* Save
    );
    [[nodiscard]] core::Result<std::vector<core::Uuid>> ReplaceWorldFromEditedScene(
        std::string_view LogicalPath,
        SceneFileForEdits File,
        world::SceneEditSet Edits,
        const gameplay::SaveGameContents* Save
    );
    void BeginInputRecording();
    [[nodiscard]] RecordedStart CaptureRecordedStart() const;
    [[nodiscard]] core::Result<PlayRecording> FinishRecording() const;
    // Gives warnings about what could not be put back.
    [[nodiscard]] core::Result<core::Json> RestoreRecordedStart(const PlayRecording& Recording);
    [[nodiscard]] bool HasRewindTimeline() const noexcept;
    void RecordTickInput(const gameplay::PlayerInputs& Inputs, f64 SimDeltaSec);
    void RecordRepeatedChange(RepeatedChange Change);
    [[nodiscard]] core::Result<void> WriteTuning(const RepeatedChange& Change);
    [[nodiscard]] core::Result<void> WriteLiveTuning(const RepeatedChange& Change);
    void RestoreLiveTuning(const core::Json& LiveTuning);
    [[nodiscard]] u32 GetReplayTicksThisFrame(u32 SteppedTicks) const noexcept;
    [[nodiscard]] bool IsReplayCatchingUp() const noexcept;
    void RepeatChange(const RepeatedChange& Change);
    // Runs Impl::Replay, just set, from its NextTick on.
    [[nodiscard]] core::Json StartReplayTicks();
    void RepeatDueChanges();
    void ReadReplayTick(gameplay::PlayerInputs& InOutInputs, f64& OutSimDeltaSec);
    void FinishReplayIfDone();
    // A rewind goes back to a world without the edits made since the recording began, but the scene keeps them.
    [[nodiscard]] core::Result<void> PutLaterEditsIntoWorld(const RecordedStart& Start);
    void CaptureKeyframeIfDue();
    [[nodiscard]] core::Result<void> RestoreKeyframe(usize Index);
    // The index of the keyframe the world went back to, when one fits.
    [[nodiscard]] std::optional<usize> RestoreKeyframeBefore(u64 EndTick);

    struct Impl;
    std::unique_ptr<Impl> Self;
};

void AddUiTextInput(const platform::Platform& Platform, const platform::TextInputFrame& Text, ui::UiInput& Input);
void TakeUiTextInput(platform::Platform& Platform, ui::UiInput& Input);
// The pointer's part of a frame for a UI on which it is at PointerPixels; nothing while it is on none.
[[nodiscard]] ui::UiInput MakeUiPointerInput(
    const platform::InputFrame& Input,
    const std::optional<core::Vec2>& PointerPixels
);
// ToWindow scales the UI's pixels to the window's points.
[[nodiscard]] platform::TextInputRequest MakeTextInputRequest(const ui::UiInputUse& Used, core::Vec2 ToWindow);

}  // namespace plana::runtime
