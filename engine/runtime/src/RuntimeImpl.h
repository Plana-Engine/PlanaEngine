#pragma once

#include <array>
#include <chrono>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

#include "AssetRecooker.h"
#include "AudioSystems.h"
#include "PlayRecording.h"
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
#include "plana/platform/InputPrompt.h"
#include "plana/platform/Platform.h"
#include "plana/render/MotionHistory.h"
#include "plana/render/Renderer.h"
#include "plana/render_extract/GraphicsSettings.h"
#include "plana/render_extract/RenderExtract.h"
#include "plana/render_extract/RenderLookTuning.h"
#include "plana/runtime/Runtime.h"
#include "plana/ui/UiWorld.h"
#include "plana/water/Water.h"
#include "plana/world/AudioClock.h"
#include "plana/world/PlayerSettings.h"
#include "plana/world/PrefabAuthoring.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/World.h"

namespace plana::runtime {

struct PendingSceneLoad {
    std::optional<gameplay::SceneLoadRequest> Request;
};

struct PendingSaveGame {
    std::vector<core::StringId> DeleteSlots;
    std::optional<core::StringId> SaveSlot;
    std::optional<core::StringId> LoadSlot;
    std::vector<gameplay::SaveSlotResultMessage> Results;
};

struct PendingUiScreens {
    std::vector<gameplay::CloseScreenRequest> Closes;
    std::vector<gameplay::OpenScreenRequest> Opens;
};

struct FrameRecordingState {
    f64 FrameSec = 0.0;
    std::chrono::steady_clock::time_point NextFrame;
    std::optional<render_extract::ViewerCameraState> ReplacedView;
    FrameImageHook OnImage;
};

enum class ReplayPhase : u8 { Idle, Playing, Rewinding, Finished, Stopped };

struct Runtime::SceneFileForEdits {
    core::Json Root;
    std::string Text;
};

// Files of one kind that are read on first use and again when they change on disk.
struct HotReloadLibrary {
    std::string_view Kind;
    std::function<std::vector<std::string>()> TakeNewlyReadPaths;
    std::function<bool(std::string_view)> Contains;
    std::function<core::Result<void>(std::string_view, const core::Json&)> Reload;
};

struct Runtime::Impl {
    Impl(RuntimeConfig InConfig, gameplay::IGameModule* InGameModule)
        : Config(std::move(InConfig))
        , GameModule(InGameModule) {}

    core::LogHistory Logs;
    const RuntimeConfig Config;
    gameplay::IGameModule* GameModule = nullptr;
    bool SceneGameModuleMismatch = false;
    bool ReleaseAssetsAfterNextFrame = false;
    // Frames show the last picture until a new scene's first tick, which poses its characters and spawns what the scene
    // file does not hold (the player's character).
    bool SceneAwaitsTick = true;
    bool SceneStarted = false;
    // The edit count of the scene the navigation mesh was built from.
    u64 NavigationEditCount = 0;
    RuntimeStats Stats{};
    FrameHistory Frames;
    core::JobSystem Jobs;
    core::JobSystem BackgroundJobs;
    platform::Platform PlatformLayer;
    platform::VirtualFileSystem Vfs;
    platform::FileWatcher Watcher;
    platform::FileWatcher ShaderWatcher;
    std::unique_ptr<AssetRecooker> GameRecooker;
    std::unique_ptr<AssetRecooker> EngineRecooker;
    std::map<std::string, std::string> FileProblems;
    asset::AssetManager Assets;
    world::World ActiveWorld;
    u32 LocalPlayers = 1;
    std::array<platform::InputActionMap, gameplay::MaxPlayerSlots> InputActions;
    physics::PhysicsWorld Physics;
    gameplay::GamePhysics GamePhysicsService{Physics};
    anim::AnimationEngine Animation;
    audio::AudioEngine Audio;
    particles::ParticleSimulation Particles;
    // An effect file open for editing: how it plays now, and the file it is saved over.
    struct ParticleEdit {
        core::Json Root;
        core::Json FileRoot;
        std::string FileText;
        std::set<std::string, std::less<>> HiddenEmitters;

        [[nodiscard]] bool IsUnsaved() const {
            return !(Root == FileRoot);
        }
    };
    std::map<std::string, ParticleEdit, std::less<>> ParticleEdits;
    std::unordered_set<std::string> ReportedUntakenRequests;
    world::SystemScheduler Systems;
    std::shared_ptr<const render::MaterialOverrideMap> MaterialOverrides;
    std::map<std::string, core::Json, std::less<>> SavedMaterialLooks;
    std::string WatchedSceneLogicalPath;
    std::vector<std::string> WatchedUiScreenPaths;
    bool UiTakesAllInput = false;
    bool UiTextEditing = false;
    bool PointerOverUi = false;
    std::optional<GameViewArea> ViewArea = GameViewArea{};
    std::vector<std::string> WatchedManifestLogicalPaths;
    std::string LastLoadedSceneText;
    core::Json LoadedSave;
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
        platform::InputFrame KeyTransitions{};
        f32 ScrollDelta = 0.0f;
        core::Vec2 RigLookDelta{0.0f, 0.0f};

        void Reset() noexcept;
        void Accumulate(const platform::InputFrame& Input, bool LatchRigLook) noexcept;
        [[nodiscard]] core::Vec2 ConsumeInto(platform::InputFrame& TickInput) noexcept;
    };

    core::Vec2 AccumulatedLookDelta{0.0f, 0.0f};
    std::array<std::optional<platform::ResolvedInputActions>, gameplay::MaxPlayerSlots> SubmittedPlayerInputs;
    bool PlayerInputSubmitted = false;
    std::optional<platform::PointerState> Pointer;
    // Keys whose press the UI or the mouse lock used: the game does not see them held or let go either.
    platform::KeySet TakenKeys;
    InputLatch Latch;
    platform::InputDeviceKind LastInputDevice = platform::InputDeviceKind::KeyboardMouse;
    core::StringId InputPromptContext;
    u64 InputPromptBindingsRevision = 0;
    u64 InputPromptImagesRevision = 0;
    bool RightMouseLooking = false;
    bool FreeCameraEnabled = true;
    render_extract::ViewerCameraState ViewerCamera;
    std::string ViewerCameraScene;
    std::map<std::string, world::TransformComponent, std::less<>> ViewerCameraPlaces;  // by scene path
    void LeaveViewerCameraPlace();
    void MoveViewerCameraTo(std::string_view ScenePath);
    bool SimulationInputSuppressed = false;
    bool SimulationPaused = false;
    bool FullReloadRequested = false;
    u32 PendingSimulationSteps = 0;
    f64 PlaySpeed = 1.0;
    bool InRenderSync = false;
    u64 CapturesTaken = 0;

    const render_extract::RenderExtractConfig ExtractConfig{
        .DeterministicClock = Config.DeterministicClock && Config.Mode == RuntimeMode::Headless,
        .FixedTimestepSec = Config.GetFixedTimestepSec(),
    };
    render_extract::RenderExtractor Extractor{render_extract::RenderExtractor::Sources{
        .Config = ExtractConfig,
        .Vfs = Vfs,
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
    ai::BehaviorService Behaviors;
    water::WaterService Water{Vfs, Assets};
    PendingSceneLoad SceneLoad;
    PendingSaveGame SaveGame;
    // A replay shows the slots of the recorded play; the first tick played after it looks at the files again.
    bool SaveSlotsAreRecorded = false;
    bool GameQuitPending = false;
    world::PlayerSettings SettingsInFile;
    PendingUiScreens UiScreenChanges;

    std::optional<FrameRecordingState> FrameRecording;

    // Everything the next tick reads, saved every few seconds of a recorded play so a rewind replays from the nearest
    // one instead of the scene start.
    struct Keyframe {
        u64 Tick = 0;
        f64 SimTimeSec = 0.0;
        u64 SimTicksExecuted = 0;
        u32 LocalPlayers = 1;
        usize RepeatedChanges = 0;
        world::World::Snapshot World;
        std::vector<std::string> UiScreens;
        // Particles live on the GPU and are not saved, so a rewind to an earlier time than this would miss some.
        f64 ParticlesGoneAtSec = 0.0;
    };
    using KeyframeList = std::vector<std::shared_ptr<const Keyframe>>;

    struct InputRecordingState {
        bool StartPending = true;
        PlayRecording Recorded;
        u64 SceneEditRecordCount = 0;
        u64 HotReloadEvents = 0;
        f64 SimTimeSec = 0.0;
        f64 LeftOutSec = 0.0;  // played since the log was full
        KeyframeList Keyframes;
        f64 KeyframeEverySec = 2.0;

        [[nodiscard]] f64 GetPlayedSec() const noexcept {
            return StartPending ? 0.0 : Recorded.Ticks.GetSimTimeSec(Recorded.Ticks.GetTickCount()) + LeftOutSec;
        }
    };
    InputRecordingState Recording;
    void NoteUnrepeatedChange(std::string_view What);

    struct ReplayState {
        ReplayPhase Phase = ReplayPhase::Idle;
        std::shared_ptr<const PlayRecording> Recorded;  // set unless Idle
        u64 NextTick = 0;
        usize NextRepeatedChange = 0;
        u64 FastUntilTick = 0;
        u64 EndTick = 0;
        core::Json Result = core::Json::MakeObject();
        // While rewinding: the tuning as people set it, by domain. The replayed ticks run with the values of their
        // time, and these come back after them.
        core::Json LiveTuning = core::Json::MakeObject();

        [[nodiscard]] bool IsRunning() const noexcept {
            return Phase == ReplayPhase::Playing || Phase == ReplayPhase::Rewinding;
        }
    };
    ReplayState Replay;

    struct RewindState {
        std::shared_ptr<const PlayRecording> Recorded;
        KeyframeList Keyframes;
        f64 KeyframeEverySec = 0.0;
        f64 LengthSec = 0.0;
        u64 SceneGeneration = 0;
    };
    RewindState Rewind;

    struct PlayStartState {
        bool Started = false;
        std::string ScenePath;
        u64 Tick = 0;
        // Set only while the game has another scene loaded; otherwise they are Impl::SceneEdits.
        world::SceneEditSet SceneEdits;
    };
    PlayStartState PlayStart;

    struct SequencePreviewState {
        core::Uuid Player;
        bool Playing = false;
        std::optional<f64> SeekSec;  // until a tick takes it
    };
    std::optional<SequencePreviewState> Preview;
    [[nodiscard]] core::Degrees GameCameraFovY() const;
    bool Initialized = false;

    void ResetAfterWorldReplacement();
    void SetRandomSeed(u64 Seed);
    void ChooseRandomSeed();
    void SetSceneEdits(world::SceneEditSet Edits);
    // The open scene, its file as last read, with these edits on it.
    [[nodiscard]] core::Result<world::EditedScene> ReadEditedScene(const world::SceneEditSet& Edits) const;
    [[nodiscard]] core::Result<void> LoadScratchWorld(
        world::World& Out,
        const core::Json& Scene,
        const world::SceneEditSet& InstanceEdits
    ) const;
    // What turns From into To, put into the world the game goes on in.
    [[nodiscard]] core::Result<void> ApplySceneDifference(const world::EditedScene& From, const world::EditedScene& To);
    // Forgets the edits a file has now.
    void KeepOnlyUnsaved(std::span<const core::Uuid> Unsaved);
    [[nodiscard]] core::Result<void> ReapplyInstanceEdits(const world::SceneEditSet& InstanceEdits);
    // The scene file as SceneEditSet::ApplyTo needs it: every entity with its uuid. An empty scene for no path and
    // for a particle effect, which holds no entities.
    [[nodiscard]] core::Result<core::Json> SceneRootForEdits(std::string_view ScenePath, std::string_view Text) const;
    [[nodiscard]] core::Result<SceneFileForEdits> ReadSceneFileForEdits(std::string_view LogicalPath) const;
    // The open scene without its file, which may be gone or broken by now.
    [[nodiscard]] core::Result<SceneFileForEdits> ReadSceneAsLastRead() const;
    [[nodiscard]] std::vector<core::PrefabPath> ListBasesOfOpenPrefab() const;
    void StopWatchingScene();
    [[nodiscard]] std::vector<HotReloadLibrary> ListHotReloadLibraries();
    [[nodiscard]] core::Json InspectHotReload() const;
    [[nodiscard]] core::Json InspectGame() const;
    [[nodiscard]] core::Json InspectAudio() const;
    [[nodiscard]] core::Result<core::Json> ReadParticleFile(std::string_view Path, std::string& OutText) const;
    [[nodiscard]] core::Result<ParticleEdit*> OpenParticleEdit(std::string_view Path);
    [[nodiscard]] core::Result<void> ShowParticleEdit(std::string_view Path, const ParticleEdit& Edit);
    // Returns the scene's own entities that hang under another part now; that is an edit of the scene.
    [[nodiscard]] core::Result<std::vector<core::Uuid>> ReloadPrefab(
        const core::PrefabPath& Path,
        const core::Json& Root
    );
    [[nodiscard]] core::Result<void> RefreshCachedPrefab(std::string_view Path, const core::Json& Root);
    [[nodiscard]] core::Result<void> TakeParticleFile(std::string_view Path, const core::Json& Root);
    void PlayOpenEffectAsItEnds(std::string_view Path);
    [[nodiscard]] core::Result<void> ReloadParticleFile(std::string_view Path, const core::Json& Root);
};

// Every tuning at its defaults, then as its tuning file says; the error names each wrong file, which keeps the
// defaults.
[[nodiscard]] core::Result<void> LoadTuningFiles(world::World& Target, const platform::VirtualFileSystem& Vfs);

void WatchForHotReload(platform::FileWatcher& Watcher, std::string_view LogicalPath, std::string_view PhysicalPath);

}  // namespace plana::runtime
