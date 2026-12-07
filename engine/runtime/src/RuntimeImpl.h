#pragma once

// Private state of plana::runtime::Runtime (PIMPL). Only the runtime's own sources include this.

#include <array>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "plana/anim/AnimationSystem.h"
#include "plana/asset/AssetManager.h"
#include "plana/audio/AudioEngine.h"
#include "plana/core/FramePacer.h"
#include "plana/core/JobSystem.h"
#include "plana/core/LogHistory.h"
#include "plana/core/Timer.h"
#include "plana/gameplay/CameraRigSystem.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/FileWatcher.h"
#include "plana/platform/InputActionMap.h"
#include "plana/platform/Platform.h"
#include "plana/render/MotionHistory.h"
#include "plana/render/Renderer.h"
#include "plana/runtime/InputTickLog.h"
#include "plana/runtime/RenderLookTuning.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/AudioClock.h"
#include "plana/world/ParticleSimulation.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/TuningDomainRegistry.h"
#include "plana/world/TuningStore.h"
#include "plana/world/World.h"

namespace plana::runtime {

struct Runtime::Impl {
    // First, so it records the log lines of every other member's construction and teardown.
    core::LogHistory Logs;
    RuntimeConfig Config{};
    bool SceneGameModuleMismatch = false;
    RuntimeStats Stats{};
    core::JobSystem Jobs;
    platform::Platform PlatformLayer;
    platform::VirtualFileSystem Vfs;
    platform::FileWatcher Watcher;
    // Shader Hot Reload watch list (.slang sources), polled apart from the JSON Watcher.
    platform::FileWatcher ShaderWatcher;
    asset::AssetManager Assets;
    world::World ActiveWorld;
    world::TuningStore Tuning;
    world::TuningDomainRegistry TuningRegistry;
    platform::InputActionMap InputActions;
    physics::PhysicsWorld Physics;
    anim::AnimationSystem Animation;
    audio::AudioEngine Audio;
    gameplay::CameraRigSystem CameraRig;
    // Visual-only particles of every ParticleEffect and played effect (world.particles and world.particle_frame
    // systems; the renderer simulates and draws them on the GPU).
    world::ParticleSimulation Particles;
    // Game time of the current rendered frame for particles: the frame time at the play speed, 0 while paused (the
    // ticks' own time when single-stepping).
    f64 ParticleFrameDeltaSec = 0.0;
    // Request types already logged as left untaken at a tick end (logged once each, so a disabled consumer does not
    // flood the log).
    std::unordered_set<std::string> ReportedUntakenRequests;
    world::SystemScheduler Systems;
    // Per fixed tick inputs shared by the engine systems (filled in StepFrame before the stages run).
    struct SimTickState {
        platform::ResolvedInputActions Resolved{};
        f64 EffectiveSimDeltaSec = 0.0;
        f64 SimSpeed = 1.0;
        // False while paused, in slow motion or fast forward: the sound card only plays real-time ticks.
        bool RealTime = true;
        bool UseDeterministicDelta = false;
    };
    SimTickState CurrentTick{};
    ToonLookStore ToonLook;
    PostProcessLookStore PostProcessLook;
    EnvironmentLookStore EnvironmentLook;
    RenderLookLutCache LookLutCache;
    // Live material look overrides (RuntimeMaterials.cpp), shared read-only with each RenderScene; replaced, never
    // mutated in place, so a scene already handed to the renderer keeps its snapshot.
    std::shared_ptr<const render::MaterialOverrideMap> MaterialOverrides;
    std::string WatchedSceneLogicalPath;
    std::string WatchedTuningLogicalPath;
    std::string WatchedManifestLogicalPath;
    std::string LastLoadedSceneText;
    // Authored changes since the scene was loaded (agent entity.spawn / entity.patch); SaveScene writes them.
    world::SceneEditSet SceneEdits;

    std::unique_ptr<render::Renderer> RendererLayer;
    core::FixedTimestepStepper Stepper;
    core::FramePacer Pacer;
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
    InputLatch Latch;
    bool RightMouseLooking = false;
    bool FreeCameraEnabled = true;
    bool SimulationInputSuppressed = false;
    bool SimulationPaused = false;
    // Fixed ticks still to run at normal speed while paused (RequestSimulationStep).
    u32 PendingSimulationSteps = 0;
    // SetPlaySpeed: below 1 scales each tick's dt, above 1 scales how much wall time the fixed stepper sees.
    f64 PlaySpeed = 1.0;
    bool RebuildRestartAvailable = false;
    bool RebuildRestartRequested = false;
    bool InRenderSync = false;

    // Previous presented frame's transforms / palettes / morph weights for TAA motion vectors.
    render::MotionHistoryCache MotionHistory;
    std::array<std::vector<StageCallbackEntry>, static_cast<usize>(FrameStage::Count)> StageCallbacks{};
    std::vector<BoundaryHookEntry> BoundaryHooks;
    u64 NextCallbackId = 1;
    bool InBoundaryHook = false;

    // Per timeline entity (EntityId bits): loaded clips and the open music stream. A cache: dropping it only
    // reloads the assets and reopens the stream at the timeline's current time.
    struct TimelineCacheEntry {
        std::string ClipPath;
        std::string CameraClipPath;
        std::string AudioPath;
        asset::AnimationLease Clip;
        asset::AnimationLease CameraClip;
        audio::AudioStreamHandle Stream{};
        bool AudioFailed = false;
        bool StreamPlaying = false;
    };
    std::unordered_map<u64, TimelineCacheEntry> Timelines;

    // Input replay (RuntimeReplay.cpp). Every scene start (load, reload, clear, replay) restarts the recording; its
    // start state is taken at the first tick that follows, so edits made before that tick belong to the start.
    struct InputRecordingState {
        bool StartPending = true;
        u64 StartTick = 0;
        std::string ScenePath;
        // The loaded scene file text with the unsaved authored changes (SceneEdits) applied.
        nlohmann::json StartScene;
        // Domain name -> SnapshotFunction() of every tuning domain that has one.
        nlohmann::json Tuning;
        u64 WorldSeed = 0;
        // Change counters at the previous recorded tick; a difference is a change the replay will not repeat.
        u64 SceneEditRecordCount = 0;
        u64 HotReloadEvents = 0;
        std::vector<u64> TuningRevisions;
        nlohmann::json UnrepeatedChanges = nlohmann::json::array();
        InputTickLog Ticks;
    };
    InputRecordingState Recording;

    struct ReplayState {
        bool Active = false;
        std::string Source;
        InputTickLog Ticks;
        u64 NextTick = 0;
        // Ticks before this one run many per frame, without sound (watch_last_sec).
        u64 FastUntilTick = 0;
        std::string ExpectedStateHash;
        // "idle" (never played), "playing", "finished" or "stopped", and the last finished replay's comparison.
        std::string Phase = "idle";
        nlohmann::json Result = nlohmann::json::object();
    };
    ReplayState Replay;
    bool Initialized = false;
};

}  // namespace plana::runtime
