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
#include "plana/core/Result.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/platform/Platform.h"
#include "plana/render/Renderer.h"
#include "plana/render_extract/RenderExtract.h"
#include "plana/runtime/GameProjectConfig.h"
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
class CameraRigEngine;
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

// Explicit update pipeline stages matching ARCHITECTURE.md §3.3 (the ECS SystemScheduler stages):
// Input -> PrePhysics -> Physics -> TransformSync -> PostPhysics -> Animation -> StateTransition -> FrameUpdate ->
// Extract -> Render

struct FrameContext {
    u64 FrameIndex = 0;
    u64 SimTick = 0;
    f64 FixedDeltaSec = core::DefaultFixedTickSec;
    f64 FrameDeltaSec = 0.0;
    f64 InterpolationAlpha = 0.0;
    u64 RandomSeed = 0;
    platform::InputFrame Input{};
};

// Seed of the deterministic random stream when none is given (a fixed arbitrary value).
inline constexpr u64 DefaultRandomSeed = 0x504C414E415F4D30ULL;

struct RuntimeConfig {
    std::string InstanceName = "plana-0";
    // The language the UI shows (a code such as "en", its loc/<code>.json string tables); empty shows the default
    // language.
    std::string UiLanguage;
    // Every UI string 40% longer and between [ ], to find text that would not fit a longer language.
    bool UiPseudoLocalized = false;
    RuntimeMode Mode = RuntimeMode::Headless;
    GraphicsMode Graphics = GraphicsMode::Auto;
    bool EnableGpuValidation = true;
    bool EnableVSync = true;
    platform::WindowDescription Window{};
    // The game's project-wide settings (plana_project.json); the defaults run plana.exe without a game.
    GameProjectConfig Project{};
    // Most fixed ticks one frame runs to catch up after a slow frame (Godot max_physics_steps_per_frame, Unity Maximum
    // Allowed Timestep). Time owed beyond it is dropped: the game plays slower than real time instead of falling
    // further behind (RuntimeStats::DroppedSimTimeSec).
    u32 MaxTicksPerFrame = 8;
    u64 RandomSeed = DefaultRandomSeed;
    u32 WorkerThreads = 0;
    u64 MaxFrames = 0;
    // Leading frames that still execute normally but are excluded from the wall-clock and CPU-stage
    // timing aggregates (total/avg/max), so benchmarks measure steady state instead of startup
    // costs such as shader compilation, pipeline creation, and first asset uploads.
    u64 TimingWarmupFrames = 0;
    bool DeterministicClock = true;
    // Seconds each frame advances on the deterministic clock; 0 = the fixed step (one tick per frame, drawn as is).
    // Another value is a virtual display rate (1/144: a 144 Hz screen over slower ticks), so headless tests see frames
    // between ticks and the render interpolation that blends them.
    f64 DeterministicFrameDeltaSec = 0.0;

    // Seconds one fixed tick simulates (Project.FixedTickHz).
    [[nodiscard]] f64 GetFixedTimestepSec() const noexcept {
        return Project.GetFixedTimestepSec();
    }
    // Seconds one frame advances on the deterministic clock (DeterministicFrameDeltaSec, or the fixed step).
    [[nodiscard]] f64 GetDeterministicFrameSec() const noexcept {
        return DeterministicFrameDeltaSec > 0.0 ? DeterministicFrameDeltaSec : GetFixedTimestepSec();
    }
    // Every rendered frame waits for the GPU and copies its image to the readback buffer, so a caller can save each
    // presented frame (offline movie output) without rendering it a second time. Off: only captures read back.
    bool EnableFrameReadback = false;
    // Window mode plays the mixed audio on the default sound card, and the card's ring level paces fixed
    // ticks (audio::ComputeAudioPaceScale). Headless never opens a device; no sound card just logs a warning.
    bool EnableAudioDevice = true;
    u32 AudioDeviceRingFrames = 9600;

    // Extra 'engine://' root (and its cooked/) mounted above the content folders found next to the executable; empty:
    // none.
    std::string ContentRootDirectory;
    // Explicit 'game://' root; empty finds games/<GameModule->GetName()>/content (VfsConfig::GameProjectName).
    std::string GameContentRootDirectory;
    // Cooked asset manifests read in this order, each that exists: the engine's, then the active game's (its
    // content/cooked/, cmake/PlanaGameProject.cmake).
    std::vector<std::string> AssetManifestPaths{"cooked/asset_manifest.json", "game://cooked/asset_manifest.json"};
    std::string InitialScenePath;
    // A UI screen (.ui.json) to show from the start (LoadUiScreen), such as a designer previewing it; a screen that
    // does not load fails Initialize.
    std::string InitialUiScreenPath;
    // Writable 'captures' VFS mount for screenshots; empty picks '<repo>/scratch/captures'
    // (VfsConfig::CaptureDirectory).
    std::string CaptureDirectory;
    // Writable 'saves' VFS mount for player save files; empty picks '<repo>/scratch/saves/<game>' or the player's data
    // folder (VfsConfig::SaveDirectory).
    std::string SaveDirectory;
    // Lets trusted callers (CLI arguments, tests, DevTools) pass physical paths wherever the VFS reads or writes a file
    // (LoadScene, SaveScene, config files).
    // Agent RPCs never get this: they resolve through VirtualFileSystem::ResolveMounted*Path.
    bool AllowPhysicalPaths = true;
    bool EnableHotReload = true;
    // Minimum wall-clock interval between Hot Reload polls. Unset: Headless polls every frame (tests rely on
    // immediate reloads) and windowed modes every 100 ms. Benchmarks disable Hot Reload instead, since each
    // Headless poll reads and hashes every watched file.
    std::optional<u32> HotReloadPollIntervalMs;
    // Shader Hot Reload: watch every .slang file of the renderer's shader directory and rebuild all pipelines when
    // one changes (on the same poll interval). Unset: on for windowed modes, off for Headless, because each
    // Headless poll reads and hashes every watched shader. Also needs EnableHotReload.
    std::optional<bool> EnableShaderHotReload{};
    // Slang shader source directory; empty finds the engine's own (Renderer ResolveShaderDirectory).
    std::string ShaderSearchDirectory{};
    bool EnableAgentIpc = false;
    u16 AgentIpcPort = 0;

    // Optional non-owning title/sample gameplay module (games/*).
    gameplay::IGameModule* GameModule = nullptr;
};

// Version of the capture metadata JSON (Runtime::BuildCaptureMetadata); bump it when a field changes meaning.
inline constexpr i64 CaptureMetadataVersion = 1;

struct StageTimingStats {
    f64 LastMs = 0.0;
    f64 TotalMs = 0.0;
    f64 AverageMs = 0.0;
    f64 MaxMs = 0.0;
};

struct RuntimeStats {
    u64 FramesExecuted = 0;
    // Frames that contributed to the timing aggregates (FramesExecuted minus the warm-up frames).
    u64 TimedFrames = 0;
    u64 SimTicksExecuted = 0;
    f64 LastFrameTimeMs = 0.0;
    // Total/Average/Max cover only the TimedFrames; LastFrameTimeMs always reflects the latest frame.
    f64 TotalWallTimeMs = 0.0;
    f64 AverageFrameTimeMs = 0.0;
    f64 MaxFrameTimeMs = 0.0;
    // TimedFrames whose CPU wall time exceeded GetLongFrameThresholdMs() (1.5 fixed ticks). A running
    // counter (never reset by perf_inspect reset_peaks); take deltas between snapshots. Meaningful for headless and
    // uncapped runs; with FIFO vsync the frame loop blocks in bursts (~3 refreshes every third frame) while the
    // display still updates every refresh, so a window run counts display misses from frames vs elapsed time instead.
    u64 LongFrames = 0;
    // Fixed ticks the latest frame ran, and the most any frame ran (0 on frames between ticks, above 1 while catching
    // up).
    u32 LastFrameTicks = 0;
    u32 MaxFrameTicks = 0;
    // CPU wall time of one fixed tick (every stage from Input to Animation), over the ticks of TimedFrames; its budget
    // is the fixed step (RuntimeConfig::GetFixedTimestepSec). A tick slower than that cannot keep up, however fast
    // rendering is.
    f64 LastTickTimeMs = 0.0;
    f64 AverageTickTimeMs = 0.0;
    f64 MaxTickTimeMs = 0.0;
    u64 TimedTicks = 0;
    f64 TotalTickTimeMs = 0.0;
    // Simulation time thrown away because a frame owed more than RuntimeConfig::MaxTicksPerFrame ticks, and how many
    // frames did that: while it grows, the game plays slower than real time. Running counters (take deltas).
    f64 DroppedSimTimeSec = 0.0;
    u64 FramesWithDroppedSimTime = 0;
    u64 HotReloadEventsApplied = 0;
    u64 ShaderHotReloadsApplied = 0;
    std::array<StageTimingStats, world::StageCount<world::SystemStage>> StageTimings{};
};

// Where a frame hook runs in Runtime::StepFrame (tools and tests that observe frames; per-tick logic is a scheduled
// system, AGENTS.md rule `scheduled-systems`). BeforeTicks: after the frame's input is polled, before its fixed ticks;
// what it queues is applied at the frame-start sync point. BeforeRender: after the Extract systems, before the frame
// is drawn (also before an offscreen capture).
enum class FrameHookPoint : u8 {
    BeforeTicks,
    BeforeRender,
};
using FrameHook = std::function<void(const FrameContext&)>;
using FrameBoundaryHook = std::function<void()>;

// Runtime::GetViewerCameraInfo.
struct ViewerCameraInfo {
    bool Enabled = false;
    // Placed from the active camera since the scene opened; until then the pose is meaningless.
    bool Placed = false;
    core::WorldPosition64 Position{0.0, 0.0, 0.0};
    core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
};

class Runtime {
public:
    Runtime();
    ~Runtime();

    // Registers the component types of the modules the runtime owns (physics, anim, camera rig) on a world. The
    // runtime's own world and the agent's schema-only world both call it, so they always list the same components.
    static void RegisterEngineComponents(world::World& TargetWorld);

    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;

    // A failure is logged, says why it failed, and leaves the Runtime ready to initialize again.
    [[nodiscard]] core::Result<void> Initialize(const RuntimeConfig& InConfig);
    void Shutdown();

    [[nodiscard]] bool IsInitialized() const noexcept;
    [[nodiscard]] bool IsGraphicsActive() const noexcept;

    u64 RegisterFrameHook(FrameHookPoint Point, FrameHook Hook);
    void UnregisterFrameHook(u64 HookId);
    u64 RegisterFrameBoundaryHook(FrameBoundaryHook Hook);
    void UnregisterFrameBoundaryHook(u64 HookId);

    void SetFreeCameraEnabled(bool Enabled) noexcept;

    // The viewer camera, as an editor's scene view (DevTools turns it on while the scene is not playing): a free-fly
    // camera the runtime keeps apart from the world, so scene files, the simulation and replays never see it. While on,
    // frames are drawn from it with the active camera's Projection and Exposure (no depth of field), the free-camera
    // keys fly it instead of a FreeFlyCamera, the person's input does not reach the game (injected input still does)
    // and the mouse is never locked. It starts where the active camera is drawn the first time a scene is shown, and
    // keeps its pose while the same scene is reopened.
    void SetViewerCameraEnabled(bool Enabled) noexcept;
    [[nodiscard]] ViewerCameraInfo GetViewerCameraInfo() const noexcept;

    // While suppressed, the person's keyboard, mouse and gamepad input does not reach the game (DevTools: the 3D
    // Viewport does not have input focus, or a text box does) and the mouse lock is released. Input queued with
    // Platform::InjectInput (AI agent, tests) still reaches the game.
    void SetSimulationInputSuppressed(bool Suppressed) noexcept;

    // The named actions and axes the player in Slot (gameplay::PlayerComponent.Slot, 1 to MaxPlayerSlots - 1) holds
    // for the next fixed tick only (another pad, the network, an agent); a slot given nothing reads as all released.
    // Slot 0 is this machine's own input and is evaluated from the keyboard, mouse and pad. Returns false for slot 0
    // or a slot past MaxPlayerSlots.
    [[nodiscard]] bool SubmitPlayerInput(u32 Slot, const platform::ResolvedInputActions& Actions);

    // The pause of tools (DevTools, agents). The game pauses itself with a paused game state (IsGamePaused); the two
    // are apart, so resuming one never resumes the other, and either makes the ticks paused ticks.
    // A paused tick still runs every system with zero dt, which must leave the world unchanged (no smoothing
    // that snaps to its target at dt 0; tests/runtime/TestSimulationStep.cpp). Resuming drops any pending single steps.
    void SetSimulationPaused(bool Paused) noexcept;
    [[nodiscard]] bool IsSimulationPaused() const noexcept;
    // True while the game is in a state it registered as paused (gameplay::GameStateResource::PausedStates): ticks
    // move nothing, a requested single step included, until the game leaves the state.
    [[nodiscard]] bool IsGamePaused() const noexcept;
    // While paused, runs the next `Ticks` fixed ticks at normal speed and then stays paused (DevTools
    // Simulation > Step, F10). Requests add up; ignored when not paused. Step-back needs tick snapshots (planned).
    void RequestSimulationStep(u32 Ticks = 1) noexcept;
    [[nodiscard]] u32 GetPendingSimulationSteps() const noexcept;
    // Play speed for watching the game (DevTools Ctrl+- / Ctrl+=, agent `sim_set_speed`), clamped to [MinPlaySpeed,
    // MaxPlaySpeed]. Below 1 every tick advances a shorter time (smooth slow motion); above 1 more ticks run per
    // frame at the normal step, so physics keeps its usual step size (the headless deterministic clock keeps one tick
    // per frame and ignores fast forward). The only simulation speed control; not saved anywhere. Sound plays only at
    // real-time speed.
    static constexpr f64 MinPlaySpeed = 0.05;
    static constexpr f64 MaxPlaySpeed = 4.0;
    void SetPlaySpeed(f64 Speed) noexcept;
    [[nodiscard]] f64 GetPlaySpeed() const noexcept;
    // The newest log lines of this process (agent `log_read`, DevTools AI chat problem count).
    [[nodiscard]] const core::LogHistory& GetLogHistory() const noexcept;

    // Declarative .scene.json and Tuning management (auto-registers files for Hot Reload).
    // A missing file is NotFound, a file that is not a valid scene InvalidData.
    [[nodiscard]] core::Result<void> LoadScene(std::string_view LogicalOrPhysicalPath);
    // Writes the loaded scene file (re-read from disk; an empty scene after ClearWorldScene) with the recorded
    // authored changes (GetSceneEdits) applied, so values the simulation moved are never saved (AGENTS.md
    // rule `shared-editor-commands`). Saving to the loaded file clears the recorded changes. OutSkipped (optional)
    // receives edited entities that are neither in the file nor spawned through the change set. A file that cannot be
    // written is IoFailed.
    // Edits made inside prefab instances are not written to the scene: they are saved into their prefab files first
    // and every live instance of those prefabs takes them (world::TakePrefabPatchBacks, PrefabLibrary::Reload);
    // OutPrefabs (optional) receives the prefab files written, with their live instance counts. When a prefab file
    // cannot take the edits nothing is written.
    [[nodiscard]] core::Result<void> SaveScene(
        std::string_view LogicalOrPhysicalPath,
        std::vector<core::Uuid>* OutSkipped = nullptr,
        std::vector<world::PrefabPatchBack>* OutPrefabs = nullptr
    );
    // Authored changes since the scene was loaded or cleared. Every world edit that should be saveable
    // (agent entity_spawn / entity_patch, DevTools Inspector) records itself here right after it is applied.
    [[nodiscard]] world::SceneEditSet& GetSceneEdits() noexcept;
    [[nodiscard]] const world::SceneEditSet& GetSceneEdits() const noexcept;
    // Scene file the active world was last loaded from (empty after ClearWorldScene).
    [[nodiscard]] const std::string& GetLoadedScenePath() const noexcept;
    // Fast Restart (engine_rebuild_restart; the format is plana/gameplay/SaveGame.h, SaveScope::FastRestart). Write
    // keeps everything the last tick left (every entity and field, engine state, the tick, the pause, the unsaved scene
    // edits) in a file. Load puts such a file in place of the running game before the next tick: its scene, the saved
    // values, then the tick, the pause and the edits, so play goes on where it was, also after a rebuild. It returns
    // what this build could not take (empty when nothing changed). A file it cannot read changes nothing; a scene it
    // cannot load fails as LoadScene does.
    [[nodiscard]] core::Result<void> WriteFastRestart(std::string_view LogicalOrPhysicalPath) const;
    [[nodiscard]] core::Result<std::vector<std::string>> LoadFastRestart(std::string_view LogicalOrPhysicalPath);
    void ClearWorldScene(std::string_view NewSceneName = "empty");

    u32 PollHotReload();
    // DevTools F5 / Ctrl+R: the next Hot Reload poll runs this frame, re-reads every watched file by content (not by
    // timestamp) and reloads the cooked asset manifest, for changes the file watch missed.
    void RequestFullReload() noexcept;
    // Rebuilds the renderer's shaders when a watched .slang file changed (separate from the JSON Hot Reload queue).
    // Returns 1 when a reload was applied.
    u32 PollShaderHotReload();

    // Extracts an immutable RenderScene snapshot from ActiveWorld (WorldPosition64 -> Camera-Relative), for tools and
    // tests outside the frame: first what FrameUpdate's world.sync_frame_transforms and world.select_active_camera do,
    // then the Extract stage alone (world::SystemStage::Extract), whose render_extract.extract keeps the scene for the
    // caller.
    [[nodiscard]] render::RenderScene BuildWorldRenderScene(const render_extract::RenderExtractOptions& Options = {});

    // Synchronizes ActiveWorld to Renderer and captures an RGBA8 offscreen image on demand.
    [[nodiscard]] bool RenderAndCaptureOffscreen(render::ImageRgba8& OutImage, bool WaitForAssets = true);

    // Executes a single frame (returns false if uninitialized or quit was requested).
    [[nodiscard]] bool StepFrame();

    // Steps up to `FrameCount` frames deterministically. Returns actual frames executed.
    u64 StepFrames(u64 FrameCount);

    // Runs until quit is requested or `Config.MaxFrames` is reached.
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

    // The one way tuning values change while the engine runs: the agent's tuning_patch, DevTools fields, capture
    // restore, AI chat undo, Hot Reload of a config file and a replay all call these. PatchTuning writes the fields
    // Patch names and returns the domain's Inspect(); ReplaceTuning takes a whole config file's JSON. Both check
    // everything before they write, and the input recording keeps each change at its tick, so a replay makes it again.
    // Game-wide values (world tuning resources) are read with GetWorld().GetTuning<T>().
    [[nodiscard]] core::Result<core::Json> PatchTuning(std::string_view Domain, const core::Json& Patch);
    [[nodiscard]] core::Result<void> ReplaceTuning(std::string_view Domain, const core::Json& FileJson);

    // The live material look overrides each frame's render scene carries (RenderScene::MaterialOverrides; null = none).
    // The agent's material tools (plana/agent/MaterialOverrides.h) edit them; the runtime only hands them to the
    // renderer.
    void SetMaterialOverrides(std::shared_ptr<const render::MaterialOverrideMap> Overrides) noexcept;
    [[nodiscard]] std::shared_ptr<const render::MaterialOverrideMap> GetMaterialOverrides() const noexcept;

    [[nodiscard]] gameplay::IGameModule* GetGameModule() const noexcept;
    // True when the loaded scene declares a `required_game_module` that differs from the attached
    // IGameModule (e.g. a sample game scene opened in the engine-only `plana` runner): the scene
    // renders and simulates, but its game-rule interactions (course goals, ball launcher, ...) are inert.
    [[nodiscard]] bool IsSceneGameModuleMismatched() const noexcept;

    // The input resolver; its bindings are the World's platform::InputBindingsParams tuning resource.
    [[nodiscard]] const platform::InputActionMap& GetInputActionMap() const noexcept;

    [[nodiscard]] physics::PhysicsWorld& GetPhysicsWorld() noexcept;
    [[nodiscard]] const physics::PhysicsWorld& GetPhysicsWorld() const noexcept;

    [[nodiscard]] anim::AnimationEngine& GetAnimationEngine() noexcept;
    [[nodiscard]] const anim::AnimationEngine& GetAnimationEngine() const noexcept;

    // Music streams and the sample clock. The `audio.update` system mixes one tick of frames per fixed tick and
    // publishes world::AudioClock; in Window mode the sound card plays them (RuntimeConfig::EnableAudioDevice).
    [[nodiscard]] audio::AudioEngine& GetAudioEngine() noexcept;
    [[nodiscard]] const audio::AudioEngine& GetAudioEngine() const noexcept;

    // Engine (and game module) systems run per stage; Inspect() reports order and per-system timings.
    [[nodiscard]] world::SystemScheduler& GetSystemScheduler() noexcept;
    [[nodiscard]] const world::SystemScheduler& GetSystemScheduler() const noexcept;

    [[nodiscard]] gameplay::CameraRigEngine& GetCameraRigEngine() noexcept;
    [[nodiscard]] const gameplay::CameraRigEngine& GetCameraRigEngine() const noexcept;

    [[nodiscard]] render::Renderer* GetRenderer() noexcept;
    [[nodiscard]] const render::Renderer* GetRenderer() const noexcept;
    // The game UI's world, drawn on every rendered frame; nullptr without graphics (headless servers have no UI).
    [[nodiscard]] ui::UiWorld* GetUi() noexcept;
    // The UI world's entities and resources (world_query "world": "ui"); nullptr without UI.
    [[nodiscard]] const world::World* GetUiWorld() const noexcept;
    // Loads a screen file (.ui.json under engine:// or game://) into the game UI and, with hot reload on, reloads it
    // in place when the file changes (a failed reload keeps the screen).
    [[nodiscard]] core::Result<void> LoadUiScreen(std::string_view Path);

    [[nodiscard]] const RuntimeConfig& GetConfig() const noexcept;
    [[nodiscard]] const RuntimeStats& GetStats() const noexcept;

    // IncludeGpu = false skips the GPU section and its Device::WaitIdle, so a recorder can sample a live window
    // run without stalling the frame it measures.
    [[nodiscard]] core::Json CapturePerformanceSnapshot(bool ResetPeaks = false, bool IncludeGpu = true);
    // Reproduction info saved inside every capture PNG (render::CaptureMetadataPngKey): build commit and config,
    // loaded scene, frame and tick, the active camera's Transform/Camera/Projection/Exposure/DepthOfField, timeline
    // times and every world tuning resource ("render", "animation"). Format and limits: ARCHITECTURE 3.6
    // (Capture Metadata).
    [[nodiscard]] core::Json BuildCaptureMetadata();
    // Input replay (ARCHITECTURE 3.6, Input Replay). The runtime always records the input every fixed tick resolved
    // since the scene last started (load, reload, clear or a replay start), up to an hour; nothing is written until
    // asked. BuildInputRecording returns it as a .replay.json document whose expected end state is the current one;
    // Refused before the first recorded tick.
    [[nodiscard]] core::Result<core::Json> BuildInputRecording();
    // Puts the recording's start state back (tuning, the scene with its unsaved changes as they were, tick number,
    // world seed; current unsaved scene changes are dropped like scene_reload) and from the next frame feeds the
    // recorded ticks instead of live input. Ticks before the last WatchLastSec run fast without sound (a negative
    // value plays everything at the play speed). Live pause and single steps still work. At the end the simulation
    // pauses and InspectReplay reports whether the state matches the recording's end. Returns tick counts and
    // warnings (e.g. changes made during the recording that a replay does not repeat); a file that cannot be replayed
    // is InvalidData.
    [[nodiscard]] core::Result<core::Json> StartReplay(const core::Json& Recording, f64 WatchLastSec);
    // Stops feeding recorded input; live input drives the following ticks.
    void StopReplay() noexcept;
    [[nodiscard]] bool IsReplayActive() const noexcept;
    // {"phase": "idle" | "playing" | "finished" | "stopped", "tick", "tick_count", "result": {...}}.
    [[nodiscard]] core::Json InspectReplay() const;
    // "fnv1a64:<16 hex>" of every live entity's fields and evaluated pose and every game resource's fields, without
    // what changes per rendered frame instead of per tick (components written by FrameUpdate and Extract systems,
    // FreeFlyCamera viewers). Equal hashes mean the same simulation state within one build and platform.
    [[nodiscard]] std::string ComputeSimulationStateHash() const;

    [[nodiscard]] f64 GetLongFrameThresholdMs() const noexcept;
    [[nodiscard]] core::Json Inspect() const;
    // Names InspectEngineState accepts, in the order the agent `engine_state` tool lists them.
    [[nodiscard]] static std::span<const std::string_view> GetEngineStateNames() noexcept;
    // One engine part's internal state by name (see GetEngineStateNames): what lives outside the World's entities
    // and resources, which world_query reads. "audio" adds the world::AudioClock resource, "game" is the attached
    // IGameModule name, its scene requirement and the game state it is in. False for an unknown name. Tools read
    // engine state through this instead of linking the subsystem modules.
    [[nodiscard]] bool InspectEngineState(std::string_view Name, core::Json& OutResult) const;
    // One entity's engine-owned state: {"physics": ..., "anim": ...} (agent `entity_inspect`).
    [[nodiscard]] core::Json InspectEntityEngineState(world::EntityId Entity) const;
    // For editing tools that set an entity's Transform as scene data (agent entity_patch, undo): when physics moves
    // Entity, the body follows the edit (physics::FollowEditedTransform).
    void FollowEditedTransform(world::EntityId Entity);

private:
    // Which Initialize() stages came up, so a failure tears down exactly those (see RollBackInitialize).
    struct InitializationRollback {
        bool VfsUp = false;
        bool JobsUp = false;
        bool AssetsUp = false;
        bool PhysicsUp = false;
        bool AudioUp = false;
        bool PlatformUp = false;
    };
    void RollBackInitialize(const InitializationRollback& Rollback);
    // Registers the built-in engine systems, then the game module's systems, and builds the schedule.
    [[nodiscard]] core::Result<void> RegisterEngineSystems();
    // The UI takes the frame's input before the ticks (UiWorld::HandleInput): what it used no longer reaches gameplay,
    // and each pressed Button's action goes to the game World as a gameplay::UiActionRequest.
    void HandleUiInput(platform::InputFrame& Input);
    // One UI frame (UiWorld::Update) on the UI clock, its draw list handed to the renderer's game layer.
    void RunUiFrame(f64 DeltaSec);
    void CheckSceneGameModuleRequirement();
    void RefreshWatchedSceneAfterWrite(std::string_view LogicalOrPhysicalPath);
    // Registers the renderer's .slang sources with ShaderWatcher when shader Hot Reload is enabled.
    void WatchShaderSources();
    void RunFrameHooks(FrameHookPoint Point, const FrameContext& Context);

    // StepFrame's parts, in the order it runs them (RuntimeFrame.cpp, which defines these types).
    struct FrameClock;
    struct StageTimes;
    struct TickPace;
    struct TickTime;
    struct FixedTicksResult;
    // False when a boundary hook asked to quit.
    [[nodiscard]] bool RunBoundaryHooks();
    [[nodiscard]] FrameClock AdvanceFrameClock();
    // Input stage: Hot Reload, platform events, BeforeTicks hooks, input latch and free camera. Empty on quit.
    [[nodiscard]] std::optional<FrameContext> BeginFrame(const FrameClock& Clock, StageTimes& Stages);
    void PollHotReloadIfDue();
    // LatchFrameInput while the viewer camera is on.
    void LatchViewerFrameInput(platform::InputFrame& Input, const FrameClock& Clock);
    void LatchFrameInput(platform::InputFrame& Input, const FrameClock& Clock);
    // The frame's fixed ticks; empty when a stage failed.
    [[nodiscard]] std::optional<FixedTicksResult> RunFixedTicks(
        FrameContext& Context,
        const FrameClock& Clock,
        StageTimes& Stages
    );
    // One tick; its game time, or empty when a stage failed.
    [[nodiscard]] std::optional<f64> RunFixedTick(
        FrameContext& Context,
        const FrameClock& Clock,
        const TickPace& Pace,
        u32 TickOffset,
        StageTimes& Stages
    );
    // The tick's actions (from the recording while replaying, which also sets the tick's time), recorded if recording.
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
    // Every fixed-tick stage of world::SystemStage in order.
    [[nodiscard]] bool RunFixedTickStages(StageTimes& Stages);
    [[nodiscard]] bool RunSystemStage(world::SystemStage Stage, world::SystemContext& Context);
    // The Animation stage with no time passing, for a frame that ran no tick and for a capture: poses follow edits
    // and assets that finished loading since the last tick (WaitForAssets loads them here).
    [[nodiscard]] bool RunAnimationWithoutTick(bool WaitForAssets);
    void DropUntakenRequests(u64 Tick);
    // Writes, then loads, the save slots a SaveGameRequest and a LoadGameRequest of the tick that just ended named
    // (plana/gameplay/SaveGame.h); a load drops that tick's SceneLoadRequest. Failures are logged.
    void ApplyPendingSaveGame();
    // Writes the game into Slot's save file, and loads it: the scene and the saved values, then the state next tick.
    [[nodiscard]] core::Result<void> WriteSaveSlot(core::StringId Slot);
    [[nodiscard]] core::Result<void> LoadSaveSlot(core::StringId Slot);
    // Loads the scene a SceneLoadRequest of the tick that just ended asked for, then sends its NextState.
    void ApplyPendingSceneLoad();
    // Opens and closes the UI screens the tick asked for (OpenScreenRequest, CloseScreenRequest), closes first.
    void ApplyPendingUiScreens();
    // Reads a screen file for the UI and watches it for hot reload.
    [[nodiscard]] core::Result<core::Json> ReadUiScreenFile(std::string_view Path);
    // The world::FrameTime resource and what gameplay.drawn_camera reads of the runtime (gameplay::DrawnCameraInput).
    void SetRenderInterpolation(FrameContext& Context, const FrameClock& Clock, const FixedTicksResult& Ticks);
    void UpdateDrawnCameraInput(const platform::InputFrame& Input, f64 InterpolationAlpha);
    // A FreeFlyCamera moves every frame on the wall clock (free camera on, not the deterministic clock).
    [[nodiscard]] bool FreeFlyMovesPerFrame() const noexcept;
    // FrameUpdate and Extract stages, BeforeRender hooks, the renderer.
    [[nodiscard]] bool RunFrameStages(const FrameContext& Context, StageTimes& Stages);
    void RecordFrameStats(f64 FrameWallMs, const FrameClock& Clock, const StageTimes& Stages);

    void RecordStageDuration(world::SystemStage Stage, f64 DurationMs, bool IsTimedFrame) noexcept;
    [[nodiscard]] core::Json BuildCpuStageTimingsJson() const;
    // Inspect "ticks": ticks per frame, tick CPU time against its budget, dropped simulation time (RuntimeStats).
    [[nodiscard]] core::Json BuildTickStatsJson() const;
    void RecordTickDuration(f64 TickMs, bool IsTimedFrame) noexcept;
    // Counts time the fixed stepper dropped (more ticks owed than RuntimeConfig::MaxTicksPerFrame); warns once.
    void RecordDroppedSimTime(f64 DroppedSec);
    // Sets the world::ActiveCamera resource from world::SelectActiveCamera (warns once when the choice is ambiguous)
    // and returns it. Runs before the free-fly camera moves, before every tick and in BuildWorldRenderScene
    // (world.select_active_camera in FrameUpdate), so every reader of the resource sees the camera as it is now.
    world::EntityId UpdateActiveCamera();
    // Paused by tools or by the game.
    [[nodiscard]] bool IsTimeHeld() const noexcept;
    // The FrameTime::InterpolationAlpha of this frame from the fixed stepper's leftover fraction (see FrameTime).
    [[nodiscard]] f64 ComputeInterpolationAlpha(f64 StepperAlpha, bool DeterministicClock) const noexcept;
    // Moves the viewer camera while it is on, else the active camera when it has a FreeFlyCameraComponent (callers
    // check that the free camera is enabled).
    void ApplyFreeCameraInput(const platform::InputFrame& Input, f64 DeltaSec);
    // What ApplyFreeCameraInput moves and how fast: the placed viewer camera, the active FreeFlyCamera's Transform, or
    // nothing (both null).
    struct FreeFlightTarget {
        world::TransformComponent* Transform = nullptr;
        const world::FreeFlyCameraComponent* Controls = nullptr;
    };
    [[nodiscard]] FreeFlightTarget FindFreeFlightTarget();
    // Window mode: locks the mouse on a click in the view while an active camera rig asks for it (LockMouse) and
    // unlocks it when no rig asks (losing window focus also unlocks it, in Platform). The locking click is removed from
    // Input so it does not also act.
    void UpdateMouseLock(platform::InputFrame& Input);

    // Reads and loads a scene file (LoadScene), with a save game's values when Save is set (LoadSaveSlot).
    [[nodiscard]] core::Result<void> LoadSceneFile(
        std::string_view LogicalOrPhysicalPath,
        const gameplay::SaveGameContents* Save
    );
    // Scene load shared by LoadSceneFile and StartReplay: Root is the parsed scene, Text what
    // LastLoadedSceneText keeps. A save game's values (Save) go in right after the scene, before the player joins.
    [[nodiscard]] core::Result<void> LoadSceneJson(
        std::string_view LogicalPath,
        const core::Json& Root,
        std::string Text,
        const gameplay::SaveGameContents* Save = nullptr
    );
    // Input recording and replay steps of the fixed-tick loop (RuntimeReplay.cpp).
    void BeginInputRecording();
    void RecordTickInput(const platform::ResolvedInputActions& Actions, f64 SimDeltaSec);
    // Keeps a tuning change Patch/ReplaceTuning made, at the tick it comes before (nothing before the recording
    // starts: its start state already holds the change).
    void RecordTuningChange(core::Json Change);
    [[nodiscard]] u32 GetReplayTicksThisFrame(u32 SteppedTicks) const noexcept;
    [[nodiscard]] bool IsReplayCatchingUp() const noexcept;
    // Makes the recorded tuning changes of the next recorded tick, then replaces the tick's actions (keeping
    // KnownNames) and game time with it.
    void ReadReplayTick(platform::ResolvedInputActions& InOutActions, f64& OutSimDeltaSec);
    void FinishReplayIfDone();

    // All runtime state lives in Impl (RuntimeImpl.h) so this header does not pull in every subsystem.
    struct Impl;
    std::unique_ptr<Impl> Self;
};

}  // namespace plana::runtime
