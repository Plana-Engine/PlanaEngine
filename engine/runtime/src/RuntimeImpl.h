#pragma once

// Private state of plana::runtime::Runtime (PIMPL). Only the runtime's own sources include this.

#include <array>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include "AudioSystems.h"
#include "SceneLoadSystems.h"
#include "TimelineSystems.h"
#include "UiScreenSystems.h"
#include "plana/ai/Behavior.h"
#include "plana/ai/Navigation.h"
#include "plana/anim/AnimationEngine.h"
#include "plana/asset/AssetManager.h"
#include "plana/audio/AudioEngine.h"
#include "plana/core/FramePacer.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Json.h"
#include "plana/core/LogHistory.h"
#include "plana/core/Timer.h"
#include "plana/gameplay/CameraRigEngine.h"
#include "plana/gameplay/GameModule.h"
#include "plana/particles/ParticleSimulation.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/FileWatcher.h"
#include "plana/platform/InputActionMap.h"
#include "plana/platform/Platform.h"
#include "plana/render/MotionHistory.h"
#include "plana/render/Renderer.h"
#include "plana/render_extract/RenderExtract.h"
#include "plana/render_extract/RenderLookTuning.h"
#include "plana/runtime/InputTickLog.h"
#include "plana/runtime/Runtime.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/AudioClock.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/World.h"

namespace plana::runtime {

struct Runtime::Impl {
    // First, so it records the log lines of every other member's construction and teardown.
    core::LogHistory Logs;
    RuntimeConfig Config{};
    bool SceneGameModuleMismatch = false;
    // A scene was loaded or cleared: the next rendered frame decides which assets it still uses
    // (Runtime::RunFrameStages), and the rest are released.
    bool ReleaseAssetsAfterNextFrame = false;
    // A tick has moved game time since the scene was loaded (world::FrameTime::SceneStarted).
    bool SceneStarted = false;
    RuntimeStats Stats{};
    core::JobSystem Jobs;
    platform::Platform PlatformLayer;
    platform::VirtualFileSystem Vfs;
    platform::FileWatcher Watcher;
    // Shader Hot Reload watch list (.slang sources), polled apart from the JSON Watcher.
    platform::FileWatcher ShaderWatcher;
    asset::AssetManager Assets;
    world::World ActiveWorld;
    platform::InputActionMap InputActions;
    physics::PhysicsWorld Physics;
    // The physics queries game systems declare (World service, set when a game module is loaded).
    gameplay::GamePhysics GamePhysicsService{Physics};
    anim::AnimationEngine Animation;
    audio::AudioEngine Audio;
    gameplay::CameraRigEngine CameraRig;
    // Visual-only particles of every ParticleEffect and played effect (particles.step and particles.frame
    // systems; the renderer simulates and draws them on the GPU).
    particles::ParticleSimulation Particles;
    // Request types already logged as left untaken at a tick end (logged once each, so a disabled consumer does not
    // flood the log).
    std::unordered_set<std::string> ReportedUntakenRequests;
    world::SystemScheduler Systems;
    // Live material look overrides (SetMaterialOverrides, edited by plana/agent/MaterialOverrides.h), shared
    // read-only with each RenderScene; replaced, never mutated in place, so a scene already handed to the renderer
    // keeps its snapshot.
    std::shared_ptr<const render::MaterialOverrideMap> MaterialOverrides;
    std::string WatchedSceneLogicalPath;
    // The UI screen files shown since start (LoadUiScreen, OpenScreenRequest), reloaded when they change while
    // open.
    std::vector<std::string> WatchedUiScreenPaths;
    // A UI menu screen took the last frame's input (ui::UiInputUse::AllInputUsed): the mouse stays free.
    bool UiTakesAllInput = false;
    // The asset manifests found at start (RuntimeConfig::AssetManifestPaths), read again when one changes.
    std::vector<std::string> WatchedManifestLogicalPaths;
    std::string LastLoadedSceneText;
    // Authored changes since the scene was loaded (agent entity_spawn / entity_patch); SaveScene writes them.
    world::SceneEditSet SceneEdits;

    std::unique_ptr<render::Renderer> RendererLayer;
    // The game UI (plana::ui), made with the renderer: no graphics, no UI.
    std::unique_ptr<ui::UiWorld> Ui;
    // The UI glyph atlas texture in the renderer, and the atlas revision it holds.
    u32 GlyphAtlasTexture = core::UiNoTexture;
    u64 UploadedGlyphAtlasRevision = 0;
    core::FixedTimestepStepper Stepper;
    core::FramePacer Pacer;
    core::Timer WallTimer;
    core::Timer FrameTimer;
    core::Timer HotReloadPollTimer;
    struct FrameHookEntry {
        u64 Id = 0;
        FrameHookPoint Point = FrameHookPoint::BeforeTicks;
        FrameHook Hook;
    };

    struct BoundaryHookEntry {
        u64 Id = 0;
        FrameBoundaryHook Hook;
    };

    // Edge-triggered input (presses, releases, scroll, rig look) gathered over rendered frames until the next
    // fixed tick consumes it, so an edge that lands on a frame without a tick is never lost (RuntimeInput.cpp).
    struct InputLatch {
        platform::InputFrame KeyTransitions{};  // only its pressed and released keys are used
        f32 ScrollDelta = 0.0f;
        core::Vec2 RigLookDelta{0.0f, 0.0f};

        void Reset() noexcept;
        // ORs this frame's edges in; LatchRigLook also accumulates the frame's look delta for the camera rig.
        void Accumulate(const platform::InputFrame& Input, bool LatchRigLook) noexcept;
        // Writes the latched edges into the first fixed tick's input, returns the rig look delta, and resets.
        [[nodiscard]] core::Vec2 ConsumeInto(platform::InputFrame& TickInput) noexcept;
    };

    core::Vec2 AccumulatedLookDelta{0.0f, 0.0f};
    // Input of the other player slots for the next tick (SubmitPlayerInput); slot 0 stays unused.
    gameplay::PlayerInputs SubmittedPlayerInputs;
    InputLatch Latch;
    bool RightMouseLooking = false;
    bool FreeCameraEnabled = true;
    render_extract::ViewerCameraState ViewerCamera;
    bool SimulationInputSuppressed = false;
    bool SimulationPaused = false;
    // RequestFullReload: the next Input stage polls Hot Reload by content and reloads the asset manifest.
    bool FullReloadRequested = false;
    // Fixed ticks still to run at normal speed while paused (RequestSimulationStep).
    u32 PendingSimulationSteps = 0;
    // SetPlaySpeed: below 1 scales each tick's dt, above 1 scales how much wall time the fixed stepper sees.
    f64 PlaySpeed = 1.0;
    bool InRenderSync = false;

    // What render_extract.extract reads of Config, set by Initialize.
    render_extract::RenderExtractConfig ExtractConfig;
    // render_extract.extract's service: the config and counts it reads, and its caches between frames.
    render_extract::RenderExtractor Extractor{render_extract::RenderExtractor::Sources{
        .Config = ExtractConfig,
        .Vfs = Vfs,
        .FramesExecuted = Stats.FramesExecuted,
        .SimTicksExecuted = Stats.SimTicksExecuted,
        .HotReloadEventsApplied = Stats.HotReloadEventsApplied,
        .PlatformLayer = PlatformLayer,
        .RendererLayer = RendererLayer,
        .MaterialOverrides = MaterialOverrides,
        .ViewerCamera = ViewerCamera,
    }};
    std::vector<FrameHookEntry> FrameHooks;
    std::vector<BoundaryHookEntry> BoundaryHooks;
    u64 NextCallbackId = 1;
    bool InBoundaryHook = false;

    // runtime.timeline's clips and music streams (TimelineSystems.h).
    TimelinePlayer Timelines{Vfs, Config};
    // audio.play_sounds's playing sounds and sound files (AudioSystems.h).
    SoundPlayer Sounds{Vfs};
    // The level's navigation mesh (plana/ai/Navigation.h).
    ai::NavigationService Navigation;
    ai::BehaviorService Behaviors;
    // The scene load the running tick asked for (SceneLoadSystems.h).
    PendingSceneLoad SceneLoad;
    // The save slots the running tick asked to write and load (SceneLoadSystems.h).
    PendingSaveGame SaveGame;
    // The UI screens the running tick asked to open and close (UiScreenSystems.h).
    PendingUiScreens UiScreenChanges;

    // Input replay (RuntimeReplay.cpp). Every scene start (load, reload, clear, replay) restarts the recording; its
    // start state is taken at the first tick that follows, so edits made before that tick belong to the start.
    struct InputRecordingState {
        bool StartPending = true;
        u64 StartTick = 0;
        std::string ScenePath;
        // The loaded scene file text with the unsaved authored changes (SceneEdits) a scene file can hold applied.
        core::Json StartScene;
        // The game's flow state (gameplay::GameStateResource::Current); it outlives scene loads, so the scene does
        // not hold it.
        core::StringId StartGameState;
        // The rest of those changes: edits inside prefab instances (world::TakeInstanceEdits), made again after
        // loading.
        core::Json StartInstanceEdits;
        // Tuning name -> its values in the file format (world::TuningFileJson), for every tuning.
        core::Json Tuning;
        u64 WorldSeed = 0;
        // Change counters at the previous recorded tick; a difference is a change the replay will not repeat.
        u64 SceneEditRecordCount = 0;
        u64 HotReloadEvents = 0;
        core::Json UnrepeatedChanges = core::Json::MakeArray();
        // Every tuning change since the start (Runtime::PatchTuning / ReplaceTuning), each with the recorded tick
        // it came before: {"tick", "domain", "patch" or "replace"}. A replay makes them again.
        core::Json TuningChanges = core::Json::MakeArray();
        InputTickLog Ticks;
    };
    InputRecordingState Recording;

    struct ReplayState {
        bool Active = false;
        std::string Source;
        InputTickLog Ticks;
        u64 NextTick = 0;
        // The recording's tuning changes and the next one to make.
        core::Json TuningChanges = core::Json::MakeArray();
        usize NextTuningChange = 0;
        // Ticks before this one run many per frame, without sound (watch_last_sec).
        u64 FastUntilTick = 0;
        std::string ExpectedStateHash;
        // "idle" (never played), "playing", "finished" or "stopped", and the last finished replay's comparison.
        std::string Phase = "idle";
        core::Json Result = core::Json::MakeObject();
    };
    ReplayState Replay;
    bool Initialized = false;

    // After the world was replaced by a loaded scene or cleared: drops what belonged to the scene before
    // (simulation caches, unsaved edits, input and pacing state). A failed load never calls it, so it keeps all of
    // that.
    void ResetAfterWorldReplacement();
};

// Watches one file for hot reload. A file that cannot be watched is logged and stays unwatched: hot reload is a
// convenience and never stops the engine.
void WatchForHotReload(platform::FileWatcher& Watcher, std::string_view LogicalPath, std::string_view PhysicalPath);

}  // namespace plana::runtime
