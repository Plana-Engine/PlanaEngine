#pragma once

#include <array>
#include <chrono>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

#include "AssetRecooker.h"
#include "AudioSystems.h"
#include "PlayRecording.h"
#include "PlayerJoin.h"
#include "SceneAssets.h"
#include "SequenceSystems.h"
#include "UiVideoPlayers.h"
#include "WeatherSounds.h"
#include "plana/ai/Behavior.h"
#include "plana/anim/AnimationEngine.h"
#include "plana/asset/AssetManager.h"
#include "plana/audio/AudioEngine.h"
#include "plana/cloth/Cloth.h"
#include "plana/core/FramePacer.h"
#include "plana/core/JobPool.h"
#include "plana/core/Json.h"
#include "plana/core/LogHistory.h"
#include "plana/core/StringId.h"
#include "plana/core/Timer.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/GameState.h"
#include "plana/gameplay/Player.h"
#include "plana/gameplay/SaveGame.h"
#include "plana/gameplay/UiAction.h"
#include "plana/gameplay/UiScreen.h"
#include "plana/navigation/Navigation.h"
#include "plana/net/NetSession.h"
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
#include "plana/runtime/ParticleEffectEdits.h"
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

enum class SceneLoadStage : u8 {
    // The first tick poses the characters and spawns what the scene file does not hold (the player's character), so
    // until then there is nothing to draw.
    AwaitsFirstTick,
    AwaitsFirstPicture,
    Shown,
};

struct SceneLoadingState {
    SceneAssets Assets;
    SceneLoadStage Stage = SceneLoadStage::AwaitsFirstTick;
    bool WorldChanged = true;  // since its assets were last collected
    u32 MovedTicks = 0;
    core::Timer SinceLoaded;
    f32 Progress = 0.0f;
    std::string OpenScreen;  // the loading screen while it shows
    std::optional<core::Timer> ScreenShown;
    bool ScreenFailed = false;

    void StartOver();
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

// Files of one kind that are read on first use and again when they change on disk.
struct HotReloadLibrary {
    std::string_view Kind;
    std::function<std::vector<std::string>()> TakeNewlyReadPaths;
    std::function<bool(std::string_view)> Contains;
    std::function<core::Result<void>(std::string_view, const core::Json&)> Reload;
};

struct Runtime::Impl {
    Impl(Runtime& InOwner, RuntimeConfig InConfig, gameplay::IGameModule* InGameModule)
        : Owner(InOwner)
        , Config(std::move(InConfig))
        , GameModule(InGameModule) {}

    Runtime& Owner;
    core::LogHistory Logs;
    const RuntimeConfig Config;
    gameplay::IGameModule* GameModule = nullptr;
    bool SceneGameModuleMismatch = false;
    bool SceneStarted = false;
    // The edit count of the scene the navigation mesh was built from.
    u64 NavigationEditCount = 0;
    u64 SimTick = 0;
    RuntimeStats Stats{};
    FrameHistory Frames;
    core::JobPool Jobs;
    core::JobPool BackgroundJobs;
    platform::Platform PlatformLayer;
    platform::VirtualFileSystem Vfs;
    platform::FileWatcher Watcher;
    platform::FileWatcher ShaderWatcher;
    std::unique_ptr<AssetRecooker> GameRecooker;
    std::unique_ptr<AssetRecooker> EngineRecooker;
    std::map<std::string, std::string> FileProblems;
    asset::AssetManager Assets;
    world::World ActiveWorld;
    u32 LocalPlayerCount = 1;
    // A replay plays as the persons who were recorded; the next scene file is played by this machine's again.
    LocalPersonList OwnPersons{};
    LocalPersonList LocalPersons{};
    std::array<platform::InputActionMap, gameplay::MaxPlayerSlots> InputActions;
    physics::PhysicsWorld Physics;
    gameplay::GamePhysics GamePhysicsService{Physics};
    anim::AnimationEngine Animation;
    audio::AudioEngine Audio;
    particles::ParticleSimulation Particles;
    ParticleEffectEdits ParticleEdits{ParticleEffectEdits::Services{
        .Config = Config,
        .Vfs = Vfs,
        .Watcher = Watcher,
        .Particles = Particles,
        .ActiveWorld = ActiveWorld,
        .OpenScenePath = OpenScenePath,
    }};
    std::unordered_set<std::string> ReportedUntakenRequests;
    world::SystemScheduler Systems;
    std::shared_ptr<const render::MaterialOverrideMap> MaterialOverrides;
    // Saved, and not yet seen in the cooked material.
    std::map<std::string, core::Json, std::less<>> SavedMaterialLooks;
    std::string OpenScenePath;
    std::vector<std::string> WatchedUiScreenPaths;
    bool UiTakesAllInput = false;
    bool UiTextEditing = false;
    bool PointerOverUi = false;
    std::optional<GameViewArea> ViewArea = GameViewArea{};
    std::vector<std::string> WatchedManifestLogicalPaths;
    std::string OpenSceneText;
    core::Json LoadedSave;
    world::SceneEditSet SceneEdits;
    // Read when first asked for; gone when the scene file or a prefab may have changed.
    struct SavedScene {
        u64 Opening = 0;
        u64 FileRevision = 0;
        std::unique_ptr<world::World> Entities;
    };
    std::optional<SavedScene> SavedSceneRead;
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
        core::Vec2 PlayerLookDelta{0.0f, 0.0f};
        core::Vec2 FreeFlyLookDelta{0.0f, 0.0f};

        void Reset() noexcept;
        void Accumulate(const platform::InputFrame& Input, bool LatchPlayerLook) noexcept;
        [[nodiscard]] core::Vec2 ConsumeInto(platform::InputFrame& TickInput) noexcept;
    };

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
    render_extract::ViewerCameraState ViewerCamera;
    std::string ViewerCameraScene;
    std::map<std::string, world::TransformComponent, std::less<>> ViewerCameraPlaces;  // by scene path
    void LeaveViewerCameraPlace();
    void MoveViewerCameraTo(std::string_view ScenePath);
    bool SimulationInputSuppressed = false;
    bool MouseLockedWithoutClick = false;
    bool SimulationPaused = false;
    bool FullReloadRequested = false;
    std::optional<u32> FullReloadCount;
    u32 PendingSimulationSteps = 0;
    f64 PlaySpeed = 1.0;
    bool InRenderSync = false;
    u64 CapturesTaken = 0;

    const render_extract::RenderExtractConfig ExtractConfig{
        .DeterministicClock = Config.UsesDeterministicClock(),
        .FixedTimestepSec = Config.GetFixedTimestepSec(),
    };
    render_extract::RenderExtractor Extractor{render_extract::RenderExtractor::Sources{
        .Config = ExtractConfig,
        .Vfs = Vfs,
        .SimTick = SimTick,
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
    bool HadWindowFocus = true;

    SequenceService Sequences{Vfs, Config};
    SoundPlayer Sounds{Vfs};
    WeatherSounds WeatherPlayer{Vfs};
    ai::BehaviorService Behaviors;
    water::WaterService Water{Vfs, Assets};
    cloth::ClothSolvers Cloths;
    PendingSceneLoad SceneLoad;
    SceneLoadingState SceneLoading{.Assets = SceneAssets(Vfs, Assets)};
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
        u64 SimTick = 0;
        u32 LocalPlayerCount = 1;
        usize ReplayedChangeCount = 0;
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
        bool HotReloaded = false;  // since the last recorded tick, by a file the replay does not read again
        f64 SimTimeSec = 0.0;
        f64 LeftOutSec = 0.0;  // played since the log was full
        KeyframeList Keyframes;
        f64 KeyframeEverySec = 2.0;

        [[nodiscard]] f64 GetPlayedSec() const noexcept {
            return StartPending ? 0.0 : Recorded.Ticks.GetSimTimeSec(Recorded.Ticks.GetTickCount()) + LeftOutSec;
        }
    };
    InputRecordingState Recording;
    void NoteUnreplayableChange(std::string_view What);

    struct ReplayState {
        ReplayPhase Phase = ReplayPhase::Idle;
        std::shared_ptr<const PlayRecording> Recorded;  // set unless Idle
        u64 NextTick = 0;
        usize NextReplayedChange = 0;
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

    struct MultiplayerGame {
        std::unique_ptr<net::NetSession> Session;
        f64 ClockSec = 0.0;
        // The host's scene was asked for, and what loads next is that scene.
        bool SceneOnTheWay = false;
        // On the host.
        std::set<core::Uuid> SteeredByPlayers;
        std::set<core::Uuid> WarnedNotReplicated;
        // Over a real network even a machine without a window plays no faster than the others.
        bool RunsInRealTime = false;
        std::chrono::steady_clock::time_point NextFrame;
    };
    MultiplayerGame Multiplayer;

    struct SequencePreviewState {
        core::Uuid Player;
        bool Playing = false;
        std::optional<f64> SeekSec;  // until a tick takes it
    };
    std::optional<SequencePreviewState> Preview;
    // Of the game camera, for pictures of the game taken from another place.
    [[nodiscard]] world::ProjectionComponent FindGameLens() const;
    bool Initialized = false;

    struct SceneFileForEdits {
        core::Json Root;
        std::string Text;
    };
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
    void CloseScene();
    [[nodiscard]] std::vector<HotReloadLibrary> ListHotReloadLibraries();
    [[nodiscard]] core::Json InspectHotReload() const;
    [[nodiscard]] core::Json InspectGame() const;
    [[nodiscard]] core::Json InspectMultiplayer() const;
    [[nodiscard]] core::Json InspectAudio() const;
    // Returns the scene's own entities that hang under another part now; that is an edit of the scene.
    [[nodiscard]] core::Result<std::vector<core::Uuid>> ReloadPrefab(
        const core::PrefabPath& Path,
        const core::Json& Root
    );
    [[nodiscard]] core::Result<void> RefreshCachedPrefab(std::string_view Path, const core::Json& Root);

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
    [[nodiscard]] std::optional<ui::UiImageInfo> ResolveUiImage(std::string_view Path);
    [[nodiscard]] core::Result<void> StartUi();
    [[nodiscard]] core::Result<void> LoadInitialContent();
    [[nodiscard]] core::Result<void> RegisterGameAndSystems(
        world::World& TargetWorld,
        world::SystemScheduler& TargetSystems,
        gameplay::IGameModule* Module
    );
    [[nodiscard]] core::Json InspectSelf() const;
    [[nodiscard]] core::Result<void> PrepareWorld();
    // Takes over what a tuning's file now holds and keeps the values that were not saved to it.
    [[nodiscard]] core::Result<void> ReloadTuningFile(const world::TuningSlot& Slot, const core::Json& FileJson);
    [[nodiscard]] core::Result<core::Json> CaptureFastRestart() const;
    [[nodiscard]] core::Result<core::Json> ReadLoadedSceneFile() const;
    [[nodiscard]] core::Result<void> TryFastRestartInTrialWorld(gameplay::IGameModule* Module, core::Json Saved);
    [[nodiscard]] core::Result<std::vector<std::string>> RestoreFastRestart(core::Json Root, std::string_view Source);
    void SendUiAction(const gameplay::UiActionRequest& Request);
    void HandleUiInput(platform::InputFrame& Input);
    void UpdateInputPrompts(const platform::InputFrame& Input);
    void SetUiTextInput(const platform::TextInputState& Request);
    void RunUiFrame(f64 DeltaSec);
    void CheckSceneGameModuleRequirement();
    // Returns the scene's own entities that hang under another part now.
    [[nodiscard]] core::Result<std::vector<core::Uuid>> WritePrefabFiles(std::vector<world::PrefabFileChange>& Prefabs);
    [[nodiscard]] bool IsLoadedSceneFile(std::string_view LogicalOrPhysicalPath) const;
    void RefreshWatchedSceneAfterWrite(std::string_view LogicalOrPhysicalPath);
    void WatchShaderSources();
    void WatchAssetSources();
    // Shows the cooked materials again whose cooked look is now what was saved.
    void DropCookedMaterialLooks();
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
        CaptureUi UiInImage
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
    [[nodiscard]] gameplay::PlayerInputs ReadPlayerInputs(
        platform::InputFrame& Input,
        const FrameClock& Clock,
        u32 TickOffset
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
        core::Vec2 PlayerLookDelta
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
    [[nodiscard]] bool WaitsForSceneAssets() const noexcept;
    [[nodiscard]] bool IsSceneLoading() const noexcept;
    [[nodiscard]] bool HoldsSceneTicks();
    [[nodiscard]] bool HoldsScenePicture();
    [[nodiscard]] bool UpdateSceneAssets();
    [[nodiscard]] bool IsFirstPictureReady();
    void BeginSceneTick();
    void WriteSceneReadyIfDue(f64 TickDeltaSec);
    void NoteScenePictureShown();
    [[nodiscard]] core::Result<void> RunLoadingFrame(const FrameContext& Context);
    void OpenLoadingScreenIfDue();
    void CloseLoadingScreen();
    void ApplyPendingUiScreens();
    [[nodiscard]] core::Result<void> CheckMultiplayerCanStart() const;
    [[nodiscard]] net::NetSessionConfig MakeNetSessionConfig(u32 MaxPlayers) const;
    [[nodiscard]] std::vector<core::PersonId> ListPeopleHere() const;
    void EndMultiplayer();
    void PublishMultiplayerState(core::StringId EndReason);
    void ReceiveMultiplayer(f64 FrameDeltaSec);
    void SendMultiplayer();
    void BeginMultiplayerTick();
    void EndMultiplayerTick();
    void EnterMultiplayerScene(std::string_view LogicalPath);
    void RefuseHostScene();
    void TakeMultiplayerRequests();
    void DropRequestsOnlyTheHostMayMake();
    void ApplyPendingGameQuit();
    void SetLocalPlayerCount(u32 Count);
    void JoinLocalPlayer(u32 Slot);
    [[nodiscard]] core::PersonId ReadOrMakePlayerProfile();
    [[nodiscard]] core::Result<void> RestoreUiScreens(const std::vector<std::string>& Paths);
    void ResetRuntimeSession();
    [[nodiscard]] core::Result<core::Json> ReadAndWatchUiScreenFile(std::string_view Path);
    void SetRenderInterpolation(FrameContext& Context, const FrameClock& Clock, const FixedTicksResult& Ticks);
    void UpdateDrawnCameraInput(const platform::InputFrame& Input, f64 InterpolationAlpha);
    [[nodiscard]] bool FreeFlyMovesPerFrame() const noexcept;
    [[nodiscard]] core::Result<void> RunFrameStages(const FrameContext& Context, StageTimes& Stages);
    void RecordFrameImage();
    // Success when the device runs already or this run has none.
    [[nodiscard]] core::Result<void> StartAudioDevice();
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
    [[nodiscard]] bool IsInAnyPause() const noexcept;
    [[nodiscard]] f64 ComputeInterpolationAlpha(f64 StepperAlpha, bool DeterministicClock) const noexcept;
    void ApplyFreeFlyCameraInput(const platform::InputFrame& Input, f64 DeltaSec);
    void UpdateMouseLock(platform::InputFrame& Input);
    void UpdateFlightMouseLock(const platform::InputFrame& Devices);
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
    [[nodiscard]] core::Result<std::vector<core::Uuid>> GoToScene(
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
    [[nodiscard]] core::Result<core::Json> RestoreRecordedStart(const PlayRecording& Recorded);
    [[nodiscard]] bool HasRewindTimeline() const noexcept;
    // Called by every tick in which game time passes.
    void StartPlayIfWaiting();
    void RecordTickInput(const gameplay::PlayerInputs& Inputs, f64 SimDeltaSec);
    void RecordReplayedChange(ReplayedChange Change);
    [[nodiscard]] core::Result<void> WriteTuning(const ReplayedChange& Change);
    [[nodiscard]] core::Result<void> WriteLiveTuning(const ReplayedChange& Change);
    void RestoreLiveTuning(const core::Json& LiveTuning);
    [[nodiscard]] u32 GetReplayTicksThisFrame(u32 SteppedTicks) const noexcept;
    [[nodiscard]] bool IsReplayCatchingUp() const noexcept;
    void ReplayChange(const ReplayedChange& Change);
    // Runs Replay, just set, from its NextTick on.
    [[nodiscard]] core::Json StartReplayTicks();
    void ReplayDueChanges();
    void ReplayNextTick(gameplay::PlayerInputs& InOutInputs, f64& OutSimDeltaSec);
    void FinishReplayIfDone();
    // A rewind goes back to a world without the edits made since the recording began, but the scene keeps them.
    [[nodiscard]] core::Result<void> PutLaterEditsIntoWorld(const RecordedStart& Start);
    void CaptureKeyframeIfDue();
    [[nodiscard]] core::Result<void> RestoreKeyframe(usize Index);
    // The index of the keyframe the world went back to, when one fits.
    [[nodiscard]] std::optional<usize> RestoreKeyframeBefore(u64 EndTick);
};

// Every tuning at its defaults, then as its tuning file says; the error names each wrong file, which keeps the
// defaults.
[[nodiscard]] core::Result<void> LoadTuningFiles(world::World& Target, const platform::VirtualFileSystem& Vfs);

// Does nothing for a file inside a .pak, which cannot change.
void WatchForHotReload(
    platform::FileWatcher& Watcher,
    const platform::VirtualFileSystem& Vfs,
    std::string_view LogicalPath
);

}  // namespace plana::runtime
