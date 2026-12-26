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
#include "plana/core/PersonId.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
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
struct PrefabFileChange;
struct TransformComponent;
}  // namespace plana::world

namespace plana::net {
class INetTransport;
struct NetAddress;
struct NetSessionConfig;
}  // namespace plana::net

namespace plana::physics {
class PhysicsWorld;
}  // namespace plana::physics

namespace plana::gameplay {
class IGameModule;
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
struct UiInputResult;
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
    Off,
    // A window draws, and goes on without a picture when the GPU does not start; a headless engine does not draw.
    WindowOnly,
    // The engine does not start when it cannot draw.
    Required,
};

struct FrameContext {
    u64 FrameIndex = 0;
    u64 SimTick = 0;
    f64 FixedDeltaSec = core::DefaultFixedTickSec;
    f64 FrameDeltaSec = 0.0;
    f64 InterpolationAlpha = 0.0;
    platform::InputFrame Input{};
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
    GraphicsMode Graphics = GraphicsMode::WindowOnly;
    bool EnableGpuValidation = true;
    bool EnableVSync = true;
    platform::WindowDescription Window{};
    GameProjectConfig Project{};
    u32 MaxTicksPerFrame = 8;
    // nullopt: a new one at the start and at every Stop, so each play differs.
    std::optional<u64> RandomSeed = DefaultRandomSeed;
    // Who plays on this machine. nullopt: in a window the person of save://player_profile.json, which the first start
    // makes; without one DefaultPerson.
    std::optional<core::PersonId> Person;
    u32 WorkerThreads = 0;
    u64 MaxFrames = 0;
    u64 TimingWarmupFrames = 0;
    bool DeterministicClock = true;
    f64 DeterministicFrameDeltaSec = 0.0;

    [[nodiscard]] f64 GetFixedTimestepSec() const noexcept {
        return Project.GetFixedTimestepSec();
    }
    // A window follows real time whatever DeterministicClock says.
    [[nodiscard]] bool UsesDeterministicClock() const noexcept {
        return DeterministicClock && Mode == RuntimeMode::Headless;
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
    u32 TopSystems = 5;
};

class ParticleEffectEdits;

struct RewindTimeline {
    f64 LengthSec = 0.0;
    f64 CurrentSec = 0.0;
    // Where one recorded tick back and forward lead; a slowed play has shorter ticks. No next one at the end.
    f64 PreviousTickSec = 0.0;
    std::optional<f64> NextTickSec;
    bool Seeking = false;
    // The play went on past the longest recording, so its last part is not kept.
    bool PastRecording = false;
    // The game loaded a scene since Play began: only what came after it is here.
    bool SinceSceneLoad = false;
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

    void SetViewerCameraEnabled(bool Enabled) noexcept;
    [[nodiscard]] ViewerCameraInfo GetViewerCameraInfo() const noexcept;
    void PlaceViewerCamera(const core::WorldPosition64& Position, const core::Quat& Rotation) noexcept;
    void FocusViewerCamera(const core::WorldPosition64& Center, f32 RadiusM) noexcept;
    // Looks along an axis of the world without perspective, with Pivot in the middle; turning the camera ends it.
    void ViewAlong(const core::Vec3& Direction, const core::WorldPosition64& Pivot) noexcept;
    void ViewInPerspective() noexcept;
    void ZoomViewerCamera(f32 WheelSteps) noexcept;
    void ScaleViewerCameraSpeed(f32 WheelSteps) noexcept;
    void PanViewerCamera(core::Vec2 MousePixels) noexcept;
    void OrbitViewerCamera(const core::WorldPosition64& Pivot, core::Vec2 MousePixels) noexcept;

    void SetSimulationInputSuppressed(bool Suppressed) noexcept;
    // A game that looks with the mouse takes it without a click first, while this is on.
    void SetMouseLockedWithoutClick(bool WithoutClick) noexcept;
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
    [[nodiscard]] core::Result<std::vector<core::Uuid>> OpenSceneForEditing(
        std::string_view LogicalPath,
        world::SceneEditSet Edits
    );
    [[nodiscard]] core::Result<void> SaveScene(
        std::string_view LogicalOrPhysicalPath,
        std::vector<core::Uuid>* OutSkipped = nullptr,
        std::vector<world::PrefabFileChange>* OutPrefabs = nullptr,
        std::span<const core::Uuid> OnlyEntities = {}
    );
    // The scene as its file has it now, without the unsaved edits; empty when no file is loaded.
    [[nodiscard]] core::Result<void> ReadSavedScene(world::World& Out) const;
    // The same, kept until a file is written or loaded; null when the scene file cannot be read.
    [[nodiscard]] const world::World* FindSavedScene() const;
    // OnlyEntities and the edits SaveScene has to save with them.
    [[nodiscard]] core::Result<std::vector<core::Uuid>> CollectWithSaveDependencies(
        std::span<const core::Uuid> OnlyEntities
    ) const;
    // Saving the scene also writes the prefab files its edited instances come from. No entities = all.
    [[nodiscard]] std::vector<std::string> ListPrefabFilesOfSave(std::span<const core::Uuid> OnlyEntities) const;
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
    [[nodiscard]] core::Result<std::string> BakeNavigation();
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
    [[nodiscard]] ParticleEffectEdits& GetParticleEffectEdits() noexcept;
    [[nodiscard]] const ParticleEffectEdits& GetParticleEffectEdits() const noexcept;
    [[nodiscard]] core::Result<void> WriteFastRestart(std::string_view LogicalOrPhysicalPath) const;
    [[nodiscard]] core::Result<std::vector<std::string>> LoadFastRestart(std::string_view LogicalOrPhysicalPath);
    [[nodiscard]] core::Result<std::vector<std::string>> RebuildWorld();
    [[nodiscard]] core::Result<std::vector<std::string>> SwapGameModule(gameplay::IGameModule* Module);
    void ClearWorldScene(std::string_view NewSceneName = "empty");

    u32 PollHotReload();
    // Reads every watched file again and tries the assets that did not cook once more.
    void RequestFullReload() noexcept;
    // How many files the requested reload took in, once it ran.
    [[nodiscard]] std::optional<u32> TakeFullReloadCount() noexcept;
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
    // The tick the world is at; Stop and a rewind set it back.
    [[nodiscard]] u64 GetSimTick() const noexcept;

    [[nodiscard]] const FrameHistory& GetFrameHistory() const noexcept;
    [[nodiscard]] std::vector<SystemTimingInfo> GetSystemsByTotalTime(u32 Count) const;
    [[nodiscard]] core::Json CapturePerformanceSnapshot(const PerformanceSnapshotOptions& Options = {}) const;
    // Maxima and the recent frames are counted from now on.
    void ResetPerformancePeaks();
    [[nodiscard]] core::Json BuildCaptureMetadata();
    [[nodiscard]] core::Result<core::Json> BuildReplay() const;
    [[nodiscard]] core::Result<core::Json> StartReplay(
        const core::Json& Recording,
        std::optional<f64> WatchLastSec = std::nullopt
    );
    void StopReplay() noexcept;
    [[nodiscard]] bool IsReplayActive() const noexcept;
    [[nodiscard]] core::Json InspectReplay() const;
    [[nodiscard]] core::Result<core::Json> RewindTo(f64 SimTimeSec);

    // A game does this with HostGameRequest, JoinGameRequest and LeaveGameRequest. HostGame gives the port it opened
    // and lets in as many as a HostGameRequest that names no number.
    [[nodiscard]] core::Result<u16> HostGame(u16 Port, std::optional<u32> MaxPlayers = std::nullopt);
    [[nodiscard]] core::Result<void> JoinGame(std::string_view Address);
    // The same over another way to carry packets than UDP.
    [[nodiscard]] core::Result<void> HostGameOver(std::unique_ptr<net::INetTransport> Transport, u32 MaxPlayers);
    [[nodiscard]] core::Result<void> JoinGameOver(
        std::unique_ptr<net::INetTransport> Transport,
        const net::NetAddress& Host
    );
    void LeaveGame();
    [[nodiscard]] bool IsInMultiplayerGame() const noexcept;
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
    [[nodiscard]] static std::span<const std::string_view> GetSubsystemNames() noexcept;
    [[nodiscard]] std::optional<core::Json> InspectSubsystem(std::string_view Name) const;
    [[nodiscard]] core::Json InspectEntityEngineState(world::EntityId Entity) const;
    [[nodiscard]] core::Result<void> EditEntityComponents(
        world::EntityId Entity,
        const core::Json& Components,
        core::FieldFilter Filter
    );

private:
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
[[nodiscard]] platform::TextInputRequest MakeTextInputRequest(const ui::UiInputResult& Used, core::Vec2 ToWindow);

}  // namespace plana::runtime
