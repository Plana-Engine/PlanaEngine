#pragma once

// Private state of plana::runtime::Runtime (PIMPL). Only the runtime's own sources include this.

#include <array>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include "AudioSystems.h"
#include "SequenceSystems.h"
#include "UiVideoPlayers.h"
#include "plana/ai/Behavior.h"
#include "plana/anim/AnimationEngine.h"
#include "plana/asset/AssetManager.h"
#include "plana/audio/AudioEngine.h"
#include "plana/core/FramePacer.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Json.h"
#include "plana/core/LogHistory.h"
#include "plana/core/StringId.h"
#include "plana/core/Timer.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/GameState.h"
#include "plana/gameplay/Player.h"
#include "plana/gameplay/UiScreen.h"
#include "plana/navigation/Navigation.h"
#include "plana/particles/ParticleSimulation.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/FileWatcher.h"
#include "plana/platform/InputActionMap.h"
#include "plana/platform/Platform.h"
#include "plana/render/MotionHistory.h"
#include "plana/render/Renderer.h"
#include "plana/render_extract/GraphicsSettings.h"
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

// Requests the runtime itself carries out, taken from the world at the end of each tick (after every fixed stage),
// then applied once the tick's untaken requests are dropped.
struct PendingSceneLoad {
    std::optional<gameplay::SceneLoadRequest> Request;
};

struct PendingSaveGame {
    std::optional<core::StringId> SaveSlot;
    std::optional<core::StringId> LoadSlot;
};

struct PendingUiScreens {
    std::vector<gameplay::CloseScreenRequest> Closes;
    std::vector<gameplay::OpenScreenRequest> Opens;
};

struct Runtime::Impl {
    core::LogHistory Logs;
    RuntimeConfig Config{};
    bool SceneGameModuleMismatch = false;
    bool ReleaseAssetsAfterNextFrame = false;
    bool SceneStarted = false;
    RuntimeStats Stats{};
    FrameHistory Frames;
    // Per-frame work (systems, animation, physics). Asset loading runs on BackgroundJobs instead: a thread waiting
    // here helps run queued jobs, and a long file decode picked up that way would stall the frame.
    core::JobSystem Jobs;
    core::JobSystem BackgroundJobs;
    platform::Platform PlatformLayer;
    platform::VirtualFileSystem Vfs;
    platform::FileWatcher Watcher;
    platform::FileWatcher ShaderWatcher;
    asset::AssetManager Assets;
    world::World ActiveWorld;
    platform::InputActionMap InputActions;
    physics::PhysicsWorld Physics;
    gameplay::GamePhysics GamePhysicsService{Physics};
    anim::AnimationEngine Animation;
    audio::AudioEngine Audio;
    particles::ParticleSimulation Particles;
    std::unordered_set<std::string> ReportedUntakenRequests;
    world::SystemScheduler Systems;
    std::shared_ptr<const render::MaterialOverrideMap> MaterialOverrides;
    std::string WatchedSceneLogicalPath;
    std::vector<std::string> WatchedUiScreenPaths;
    bool UiTakesAllInput = false;
    // The game UI turned the platform's text input on (a TextInput is edited); only then does it turn it off.
    bool UiTextEditing = false;
    std::vector<std::string> WatchedManifestLogicalPaths;
    std::string LastLoadedSceneText;
    world::SceneEditSet SceneEdits;
    u64 SceneGeneration = 0;

    std::unique_ptr<render::Renderer> RendererLayer;
    std::unique_ptr<ui::UiWorld> Ui;
    std::unique_ptr<UiVideoPlayers> UiVideos;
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

    struct InputLatch {
        platform::InputFrame KeyTransitions{};  // only its pressed and released keys are used
        f32 ScrollDelta = 0.0f;
        core::Vec2 RigLookDelta{0.0f, 0.0f};

        void Reset() noexcept;
        void Accumulate(const platform::InputFrame& Input, bool LatchRigLook) noexcept;
        [[nodiscard]] core::Vec2 ConsumeInto(platform::InputFrame& TickInput) noexcept;
    };

    core::Vec2 AccumulatedLookDelta{0.0f, 0.0f};
    gameplay::PlayerInputs SubmittedPlayerInputs;
    bool PlayerInputSubmitted = false;
    InputLatch Latch;
    bool RightMouseLooking = false;
    bool FreeCameraEnabled = true;
    render_extract::ViewerCameraState ViewerCamera;
    bool SimulationInputSuppressed = false;
    bool SimulationPaused = false;
    bool FullReloadRequested = false;
    u32 PendingSimulationSteps = 0;
    f64 PlaySpeed = 1.0;
    bool InRenderSync = false;

    render_extract::RenderExtractConfig ExtractConfig;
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

    SequenceService Sequences{Vfs, Config};
    SoundPlayer Sounds{Vfs};
    navigation::NavigationService Navigation;
    ai::BehaviorService Behaviors;
    PendingSceneLoad SceneLoad;
    PendingSaveGame SaveGame;
    // The graphics settings save://settings.json holds, to write the file only when the player changed them.
    world::GraphicsQuality SettingsFileQuality = world::GraphicsQuality::High;
    PendingUiScreens UiScreenChanges;

    struct InputRecordingState {
        bool StartPending = true;
        u64 StartTick = 0;
        std::string ScenePath;
        core::Json StartScene;
        core::StringId StartGameState;
        core::Json StartInstanceEdits;
        core::Json Tuning;
        u64 WorldSeed = 0;
        u64 SceneEditRecordCount = 0;
        u64 HotReloadEvents = 0;
        core::Json UnrepeatedChanges = core::Json::MakeArray();
        core::Json RepeatedChanges = core::Json::MakeArray();
        InputTickLog Ticks;
    };
    InputRecordingState Recording;

    struct ReplayState {
        bool Active = false;
        std::string Source;
        InputTickLog Ticks;
        u64 NextTick = 0;
        core::Json RepeatedChanges = core::Json::MakeArray();
        usize NextRepeatedChange = 0;
        u64 FastUntilTick = 0;
        u64 EndTick = 0;
        // A rewind: plays every tick fast, keeps the unsaved scene edits and the recording's start, compares no hash.
        bool Rewinding = false;
        std::string ExpectedStateHash;
        std::string Phase = "idle";
        core::Json Result = core::Json::MakeObject();
    };
    ReplayState Replay;

    // The play a rewind goes back over (Runtime::RewindTo): the input recording as it was before the first rewind,
    // kept while rewinds move back and forth and dropped once a tick moves game time again or another scene loads.
    struct RewindState {
        core::Json Timeline;
        InputTickLog Ticks;
        f64 LengthSec = 0.0;
        u64 SceneGeneration = 0;
    };
    RewindState Rewind;

    // Where play began, for Stop (Runtime::StopPlay): the first tick that moves game time after a scene was opened
    // (LoadScene, ClearWorldScene) starts it, and scenes the game loads itself, rewinds and Fast Restarts keep it.
    struct PlayStartState {
        bool Started = false;
        std::string ScenePath;
        u64 Tick = 0;
    };
    PlayStartState PlayStart;
    bool Initialized = false;

    void ResetAfterWorldReplacement();
};

void WatchForHotReload(platform::FileWatcher& Watcher, std::string_view LogicalPath, std::string_view PhysicalPath);

}  // namespace plana::runtime
