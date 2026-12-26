#include "plana/editor/EditorApp.h"

#include <chrono>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

#include "EditorSessionState.h"
#include "EntitySelection.h"
#include "FileWindow.h"
#include "ViewMenu.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/core/UiDrawList.h"
#include "plana/core/Uuid.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/InputActionMap.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/world/Components.h"

namespace plana::editor {

namespace {

// The entities that draw a mesh, and those above one.
[[nodiscard]] std::unordered_set<u64> FindOutlinedTrees(const world::World& WorldRef) {
    std::unordered_set<u64> Drawn;
    WorldRef.Each<world::MeshComponent>([&](world::EntityId Entity, const world::MeshComponent&) {
        for (; WorldRef.IsAlive(Entity) && Drawn.insert(Entity.Pack64()).second;) {
            Entity = ParentOf(WorldRef, Entity);
        }
    });
    return Drawn;
}

// A box and axes where a selected entity and what is under it draw no mesh to outline.
void MarkUndrawnEntities(
    world::World& WorldRef,
    std::span<const world::EntityId> Selected,
    world::EntityId OpenPrefabRoot
) {
    if (Selected.empty()) {
        return;
    }
    const std::unordered_set<u64> Outlined = FindOutlinedTrees(WorldRef);
    const bool DrawsCameras = WorldRef.GetTuning<world::DebugDrawParams>().Cameras;
    for (const world::EntityId Entity : Selected) {
        const auto* const Place = WorldRef.TryGet<world::GlobalTransformComponent>(Entity);
        const bool Drawn =
            Outlined.contains(Entity.Pack64()) || (DrawsCameras && WorldRef.Has<world::CameraComponent>(Entity));
        if (Place == nullptr || Drawn || Entity == OpenPrefabRoot) {
            continue;
        }
        WorldRef.GetDebugDraw().AddWireBox(
            Place->Position,
            core::Vec3{0.35f, 0.35f, 0.35f},
            Place->Rotation,
            core::Vec4{1.0f, 0.58f, 0.10f, 0.95f},
            false,
            1
        );
        WorldRef.GetDebugDraw().AddWorldAxes(Place->Position, 0.65f, false, 1);
    }
}

[[nodiscard]] std::filesystem::path GetWindowEditsDirectory(const std::filesystem::path& ChatDirectory) {
    return ChatDirectory.parent_path() / "unsaved_window_edits";
}

// A prefab's or an effect's own window has a file of its own, so its edits wait until that file is opened again.
[[nodiscard]] std::filesystem::path GetUnsavedEditsPath(
    const std::filesystem::path& ChatDirectory,
    std::string_view Game,
    const runtime::Runtime& Engine
) {
    if (!Engine.IsPreviewStageShown()) {
        return ChatDirectory / std::format("unsaved_edits_{}.json", Game);
    }
    return GetWindowEditsDirectory(ChatDirectory) /
        std::format("{}_{:016x}.json", Game, core::HashString64(Engine.GetLoadedScenePath()));
}

// Those of the Editors that used the other AI chat folders and no longer run.
void OfferEditsOfOtherEditors(
    agent::UnsavedEditsFile& UnsavedEdits,
    const std::filesystem::path& PreferredChatDirectory,
    const std::filesystem::path& OwnFile
) {
    std::vector<std::filesystem::path> Files;
    std::vector<platform::ExclusiveFileLock> Marks;
    for (const std::filesystem::path& Directory : ListAiChatStateDirectories(PreferredChatDirectory)) {
        const std::vector<std::filesystem::path> Kept =
            agent::UnsavedEditsFile::ListKept(Directory / OwnFile.filename());
        if (Kept.empty() || Directory == OwnFile.parent_path()) {
            continue;
        }
        if (core::Result<platform::ExclusiveFileLock> Mark = MarkAiChatStateDirectory(Directory); Mark) {
            Marks.push_back(*std::move(Mark));
            Files.insert(Files.end(), Kept.begin(), Kept.end());
        }
    }
    UnsavedEdits.OfferAlso(std::move(Files), std::move(Marks));
}

// The prefabs and effects with edits that a window of their own left over, as "a, b".
[[nodiscard]] std::string ListWaitingWindowEdits(
    const std::filesystem::path& ChatDirectory,
    std::string_view Game,
    const runtime::Runtime& Engine
) {
    constexpr usize HashLetters = 16;
    const std::string Start = std::format("{}_", Game);
    std::set<std::string> Paths;
    std::error_code Error;
    for (const auto& Entry : std::filesystem::directory_iterator(GetWindowEditsDirectory(ChatDirectory), Error)) {
        const std::string Name = platform::PathToUtf8(Entry.path().filename());
        if (!Name.starts_with(Start) || Name.find('.') != Start.size() + HashLetters) {
            continue;
        }
        const core::Result<agent::UnsavedEditsFile::Leftover> Kept = agent::UnsavedEditsFile::Read(Entry.path());
        if (Kept && !IsOpenInAWindow(Engine, Kept->ScenePath)) {
            Paths.insert(Kept->ScenePath);
        }
    }
    std::string Listed;
    for (const std::string& Path : Paths) {
        Listed += (Listed.empty() ? "" : ", ") + Path;
    }
    return Listed;
}

}  // namespace

void EditorSession::ImplState::OnBeforeRender(const runtime::FrameContext& FrameContext) {
    PLANA_PROFILE_SCOPE("EditorSession::OnBeforeRender");
    if (!Initialized || Editor.RuntimePtr == nullptr) {
        return;
    }

    KeepSelectionOfReloadedScene();
    Editor.Selection.ForgetDead(Editor.RuntimePtr->GetWorld());
    Editor.ReportReturnedEdit();
    const bool HasFocus = Editor.RuntimePtr->GetPlatform().HasWindowFocus();
    if (const bool HadFocus = std::exchange(HadWindowFocus, HasFocus); HasFocus && !HadFocus) {
        PreferencesWindow.Read();
    }
    AskAboutLeftoverEdits();
    UpdateHandoff();
    UpdateImports();
    if (const std::optional<u32> Reloaded = Editor.RuntimePtr->TakeFullReloadCount()) {
        const usize Problems = Editor.RuntimePtr->GetFileProblems().size();
        Editor.ShowStatus(Editor.Translate(
            Problems == 0u ? "editor.status.reloaded" : "editor.status.reloaded_problems",
            {{"count", *Reloaded}, {"problems", Problems}}
        ));
    }
    if (Editor.RuntimePtr->GetPlatform().TakeCloseRequest()) {
        AskToQuit();
    }
    RunActions(std::exchange(PendingShellActions, {}));
    if (!PointerDown) {
        EndPointerDrag();
        PointerDragCancelled = false;
        Timeline.EndDrag();
        const u64 Edits = Editor.RuntimePtr->GetSceneEdits().GetRecordCount();
        render::Renderer* const Renderer = Editor.RuntimePtr->TryGetRenderer();
        if (std::exchange(EditsInReflections, Edits) != Edits && Renderer != nullptr) {
            Renderer->RecaptureReflectionProbes();
        }
    }
    UpdateRecording();
    UpdateShellState(FrameContext.FrameDeltaSec);
    NextLayoutCheckInSec -= FrameContext.FrameDeltaSec;
    if (NextLayoutCheckInSec <= 0.0) {
        NextLayoutCheckInSec = 1.0;
        RememberLayout();
    }
    const bool BottomShown = Editor.Shell.GetResource().BottomPanelShown;
    const core::StringId BottomTab = Editor.Shell.GetSelectedTab("tools");
    if (BottomShown && BottomTab == "output_log"_id) {
        OutputLog.Update();
    }
    UnsavedChanges.Update(BottomShown && BottomTab == "changes"_id);

    const platform::InputFrame Keys = std::exchange(FrameKeys, {});
    const bool Typing = IsTyping();
    const bool GamePlaysWithInput = GameHasInput();
    // While the right mouse button flies the viewer camera, the keys that move it are not shortcuts.
    const bool Flying = !GamePlaysWithInput && Keys.IsKeyDown(platform::KeyCode::MouseRight);
    const bool LeftKeyRow = ViewportFocused || Typing || Dialog.IsOpen();
    const bool Capturing = PreferencesWindow.TakeCapturedKey(Keys, LeftKeyRow) ||
        ProjectSettings.TakeAddedKey(Keys, LeftKeyRow || Editor.OpenWindow != EditorWindow::ProjectSettings);
    for (usize Row = 0; Row < EditorShortcuts.size(); ++Row) {
        const EditorShortcut& Shortcut = EditorShortcuts[Row];
        const KeyChord Chord = Editor.Preferences.Keys.GetChord(Row);
        const bool Typed = Typing && IsTextFieldChord(Chord, Editor.Shell.HoldsText(), Editor.Shell.HasUndoneTyping());
        const bool Behind = Editor.OpenWindow != EditorWindow::None && ActsOnScene(Shortcut.Command);
        const bool Allowed = !Capturing && !Typed && !Behind && !MenuTakesKeys &&
            (!Dialog.IsOpen() || Shortcut.InDialog) && (!GamePlaysWithInput || Shortcut.WhileGameHasInput) &&
            !(Flying && IsPlainChord(Chord));
        const bool Fired = Shortcut.Repeat ? ShortcutRepeats[Row].Fires(Keys, Chord, FrameContext.FrameDeltaSec)
                                           : WasChordPressed(Keys, Chord);
        if (Allowed && Fired && !IsForPickedFile(Shortcut.Command)) {
            RunCommand(Shortcut.Command);
        }
    }
    RememberSelection();
    Editor.RuntimePtr->SetViewerCameraEnabled(IsViewerCameraUsed());

    world::World& WorldRef = Editor.RuntimePtr->GetWorld();
    std::vector<u64> Outlined;
    for (const world::EntityId Entity : WorldRef.CollectWithDescendants(ListMarkedEntities())) {
        Outlined.push_back(Entity.Pack64());
    }

    // Immersive, the shell shows only the 3D view.
    Editor.Shell.GetResource().Immersive = Immersive;
    // The conversation and the Output Log follow new rows while they are scrolled to their end.
    const bool ChatRowToggled = ChatPanel != nullptr && ChatPanel->TakeRowToggled();
    const bool ChatJumps = ChatPanel != nullptr && ChatPanel->TakeScrollToEnd();
    const bool ChatAtEnd = ChatJumps || (!ChatRowToggled && Editor.Shell.IsScrolledToEnd("chat_rows"));
    const bool LogAtEnd = Editor.Shell.IsScrolledToEnd("output_log_rows");
    Editor.Shell.Update(FrameContext.FrameDeltaSec);
    if (ChatAtEnd) {
        Editor.Shell.ScrollToEnd("chat_rows");
    }
    if (LogAtEnd) {
        Editor.Shell.ScrollToEnd("output_log_rows");
    }
    PlaceViewport();
    core::UiDrawList DrawList = Editor.Shell.GetDrawList();
    DrawGizmo(DrawList);
    if (render::Renderer* const Renderer = Editor.RuntimePtr->TryGetRenderer(); Renderer != nullptr) {
        Renderer->SetSelectedEntityIds(std::move(Outlined));
        Renderer->SetUiDrawList(render::UiDrawLayer::Tools, std::move(DrawList));
    }
    ++BuiltFrames;
    KeepUnsavedEdits(std::chrono::steady_clock::now());
    RestInBackground();
}

void EditorSession::ImplState::RestInBackground() {
    constexpr std::chrono::seconds ActiveTime{10};
    constexpr std::chrono::milliseconds Rest{50};
    const auto Now = std::chrono::steady_clock::now();
    const u64 CommandsRun = Editor.Commands->GetCommandsRun();
    const bool AiWorks = ChatPanel != nullptr && ChatPanel->IsBusy();
    if (HadWindowFocus || CurrentPlayState() == EditorPlayState::Playing || AiWorks || IsRecording() ||
        std::exchange(CommandsRunWhenActive, CommandsRun) != CommandsRun) {
        ActiveAt = Now;
    }
    if (Now - ActiveAt > ActiveTime) {
        std::this_thread::sleep_for(Rest);
    }
}

// A window that opened another file keeps that one's edits under its own name, so they come back with it.
void EditorSession::ImplState::KeepUnsavedEdits(std::chrono::steady_clock::time_point Now) {
    agent::UnsavedEditsFile& UnsavedEdits = Editor.Commands->GetUnsavedEditsFile();
    if (UnsavedEditsDirectory.has_value()) {
        std::filesystem::path OwnFile =
            GetUnsavedEditsPath(*UnsavedEditsDirectory, GetUnsavedEditsGame(), *Editor.RuntimePtr);
        if (!UnsavedEdits.GetFile().empty() && OwnFile != UnsavedEdits.GetFile()) {
            UnsavedEdits.Close();
            UnsavedEdits.Open(std::move(OwnFile));
        }
    }
    Editor.Commands->KeepUnsavedEdits(Now);
}

std::string_view EditorSession::ImplState::GetUnsavedEditsGame() const {
    return GetActiveGameName().empty() ? std::string_view("engine") : std::string_view(GetActiveGameName());
}

AiChatContextInfo EditorSession::ImplState::MakeChatContext() const {
    AiChatContextInfo Info;
    Info.GameProject = std::string(GetActiveGameName());
    Info.ScenePath = Editor.RuntimePtr->GetLoadedScenePath();
    if (const world::EntityId PrefabRoot = Editor.RuntimePtr->FindOpenPrefabRoot(); PrefabRoot.IsValid()) {
        Info.PrefabRootUuid = Editor.RuntimePtr->GetWorld().GetUuid(PrefabRoot).ToString();
    }
    Info.ParticleEffectOpen = !Effect.Path.empty();
    Info.SelectedEmitter = Effect.SelectedEmitter;
    Info.SimTick = Editor.RuntimePtr->GetStats().SimTicksExecuted;
    Info.SimulationPaused = Editor.RuntimePtr->IsSimulationPaused();
    Info.PlaySpeed = Editor.RuntimePtr->GetPlaySpeed();
    const world::World& WorldRef = Editor.RuntimePtr->GetWorld();
    for (const world::EntityId Entity : Editor.Selection.GetAll()) {
        if (WorldRef.IsAlive(Entity)) {
            const auto* const Name = WorldRef.TryGet<world::NameComponent>(Entity);
            Info.Selected.push_back(
                {.Name = Name != nullptr ? Name->Name : std::string(), .Uuid = WorldRef.GetUuid(Entity).ToString()}
            );
        }
    }
    return Info;
}

void EditorSession::ImplState::OnInputStage(const runtime::FrameContext& Frame) {
    if (!Initialized || Editor.RuntimePtr == nullptr) {
        return;
    }
    // Before the ticks, so an edit that makes one crash is already kept.
    const auto Now = std::chrono::steady_clock::now();
    KeepUnsavedEdits(Now);
    Relaunch.Update(Editor.RuntimePtr->GetLoadedScenePath(), Now);
    // Before the runtime takes the frame's input from an Editor that does not give it to the game; the buttons
    // and shortcuts run with the frame's UI (OnBeforeRender).
    MenuTakesKeys = Editor.Shell.IsMenuOpen();
    if (MenuTakesKeys) {
        // The shell closes the menu or picks its row.
    } else if (
        PointerDragging &&
        (Frame.Input.WasKeyPressed(platform::KeyCode::Escape) ||
         Frame.Input.WasKeyPressed(platform::KeyCode::MouseRight))
    ) {
        TakeBackEdit("edit_undo", "editor.item.undo");
    } else if (Dialog.IsOpen()) {
        // Escape cancels the dialog and Enter confirms it, unless Enter ends typing in its field (which asks for
        // the field's action itself).
        if (WasChordPressed(Frame.Input, KeyChord{.Key = platform::KeyCode::Escape})) {
            PendingShellActions.push_back(ui::UiRequestedAction{.Action = "editor.dialog_cancel"_id});
        } else if (
            WasChordPressed(Frame.Input, KeyChord{.Key = platform::KeyCode::Enter}) && !Editor.Shell.IsEditingText()
        ) {
            PendingShellActions.push_back(ui::UiRequestedAction{.Action = "editor.dialog_confirm"_id});
        }
        Dialog.MovePick(Frame.Input, Frame.FrameDeltaSec);
    } else if (EntityLinks.IsWaitingForClick() && Frame.Input.WasKeyPressed(platform::KeyCode::Escape)) {
        EntityLinks.StopWaiting();
    } else if (
        Editor.OpenWindow != EditorWindow::None && !PreferencesWindow.IsWaitingForKey() &&
        !ProjectSettings.IsWaitingForKey() && !GameHasInput() && !Editor.Shell.IsEditingText() &&
        WasChordPressed(Frame.Input, KeyChord{.Key = platform::KeyCode::Escape})
    ) {
        PendingShellActions.push_back(ui::UiRequestedAction{.Action = "editor.window_close"_id});
    } else if (
        Editor.OpenWindow == EditorWindow::None && !GameHasInput() && !Editor.Shell.IsEditingText() && !Immersive &&
        WasChordPressed(Frame.Input, KeyChord{.Key = platform::KeyCode::Escape})
    ) {
        PendingShellActions.push_back(ui::UiRequestedAction{.Action = "editor.deselect"_id});
    }
    Editor.Shell.ReadPointer(Frame.Input);
    if (!Immersive) {
        std::vector<ui::UiRequestedAction> Pressed = Editor.Shell.HandleInput(Frame.Input);
        PendingShellActions.insert(PendingShellActions.end(), Pressed.begin(), Pressed.end());
    }
    PointerDown = Frame.Input.IsKeyDown(platform::KeyCode::MouseLeft);
    if (Frame.Input.WasKeyPressed(platform::KeyCode::MouseLeft)) {
        PressKeys.KeysDown = Frame.Input.KeysDown;
        PressedOnKeys = Editor.Shell.IsPointerOn("value_keys");
        PressedOnOutliner = Editor.Shell.IsPointerOn("page_outliner");
    }
    if (Frame.Input.WasKeyPressed(platform::KeyCode::MouseRight)) {
        PressKeys.KeysDown = Frame.Input.KeysDown;
    }
    if (PressedOnOutliner && !Effect.IsOpen() && !MenuTakesKeys && !Dialog.IsOpen() && !GameHasInput() &&
        Editor.OpenWindow == EditorWindow::None && !Editor.Shell.IsEditingText()) {
        Outliner.WalkRows(Frame.Input, Frame.FrameDeltaSec);
    }
    if (Frame.Input.WasKeyPressed(platform::KeyCode::MouseLeft) && !Editor.Shell.IsPointerOn("page_content_browser")) {
        ContentBrowser->ForgetPick();
    }
    ScrollTimeline(Frame.Input);
    FrameKeys.KeysDown = Frame.Input.KeysDown;
    FrameKeys.AddKeyTransitions(Frame.Input);
    UpdateViewportFocus(Frame.Input);
    UpdateViewportCamera(Frame.Input);
    UpdateViewportPointer(Frame.Input);
    // A chord the Editor takes over the game or the free camera must not also reach them (Ctrl+S flies back, Shift+F1
    // is the game's F1).
    bool EditorChordHeld = false;
    for (usize Row = 0; Row < EditorShortcuts.size(); ++Row) {
        const EditorShortcut& Shortcut = EditorShortcuts[Row];
        const bool TakesKey =
            Shortcut.WhileGameHasInput || (!GameHasInput() && Shortcut.Command == ShortcutCommand::SaveScene);
        EditorChordHeld =
            EditorChordHeld || (TakesKey && IsChordHeld(Frame.Input, Editor.Preferences.Keys.GetChord(Row)));
    }
    const bool SuppressSimInput = !ViewportFocused || IsTyping() || Dialog.IsOpen() || EditorChordHeld;
    Editor.RuntimePtr->SetSimulationInputSuppressed(SuppressSimInput);
    Editor.RuntimePtr->SetMouseLockedWithoutClick(GameHasInput());
    Editor.RuntimePtr->SetFreeCameraEnabled(!SuppressSimInput);
    Editor.RuntimePtr->SetViewerCameraEnabled(IsViewerCameraUsed());
    MarkUndrawnEntities(Editor.RuntimePtr->GetWorld(), ListMarkedEntities(), Editor.RuntimePtr->FindOpenPrefabRoot());
}

EditorSession::EditorSession()
    : Impl(std::make_unique<ImplState>(EditorConfig{})) {}

EditorSession::~EditorSession() {
    Shutdown();
}

bool EditorSession::Initialize(agent::EditorCommandRegistry& Commands, const EditorConfig& Config) {
    if (Impl->Initialized) {
        return true;
    }
    runtime::Runtime& TargetRuntime = Commands.GetRuntime();
    if (!TargetRuntime.IsInitialized()) {
        PLANA_LOG_ERROR("EditorSession requires an initialized Runtime");
        return false;
    }

    Impl = std::make_unique<ImplState>(Config);
    Impl->RegisterActions();
    const auto ActionNames = std::views::keys(Impl->ActionHandlers);
    if (const core::Result<void> ShellUp =
            Impl->Editor.Shell.Initialize(TargetRuntime, {ActionNames.begin(), ActionNames.end()});
        !ShellUp) {
        PLANA_LOG_ERROR("Editor shell: {}", ShellUp.error().Message);
        Impl->Editor.Shell.Shutdown();
        return false;
    }
    Impl->Editor.Commands = &Commands;
    Impl->Editor.RuntimePtr = &TargetRuntime;
    TargetRuntime.GetPlatform().SetCloseAsks(true);
    Impl->PauseIfEditorStart();
    ShowEditorGuides(TargetRuntime, true, true);
    Impl->PreferencesWindow.Start(platform::Utf8ToPath(Config.PreferencesFile), Config.OsLanguages);
    Impl->RestoreLayout();

    const std::filesystem::path PreferredChatDirectory = Config.AiChatStateDirectory.empty()
        ? GetDefaultAiChatStateDirectory()
        : platform::Utf8ToPath(Config.AiChatStateDirectory);
    ClaimedAiChatDirectory StateDirectory = ClaimAiChatStateDirectory(PreferredChatDirectory);
    if (Config.RelaunchAfterCrash) {
        Impl->Relaunch.Start(
            platform::PathToUtf8(StateDirectory.Directory),
            Config.AgentPort,
            Config.CrashedProcess.has_value(),
            std::chrono::steady_clock::now()
        );
    }
    Impl->ReturnsFromCrash = Config.CrashedProcess.has_value();
    const std::filesystem::path ChatDirectory = StateDirectory.Directory;
    Impl->ChatPanel = std::make_unique<AiChatPanel>(
        Commands,
        std::move(StateDirectory),
        Config.AgentPort,
        Config.ConnectAiChatAtStart,
        Config.AiAgents,
        Config.GameLibrary,
        Config.CrashedProcess,
        Config.StoppedRestartedProcess,
        Impl->Editor.Shell
    );
    // After the chat, which goes on in the scene the Editor restarted in.
    if (Config.KeepUnsavedEdits) {
        agent::UnsavedEditsFile& UnsavedEdits = Commands.GetUnsavedEditsFile();
        const std::string_view Game = Impl->GetUnsavedEditsGame();
        const std::filesystem::path OwnFile = GetUnsavedEditsPath(ChatDirectory, Game, TargetRuntime);
        UnsavedEdits.Open(OwnFile);
        Impl->UnsavedEditsDirectory = ChatDirectory;
        if (Impl->ChatPanel->WentOnAfterRestart()) {
            UnsavedEdits.TakeLeftoverAsLive();
        } else if (!Config.CrashedProcess.has_value() && !TargetRuntime.IsPreviewStageShown()) {
            // After a crash the other Editors start again by themselves, each with its own edits.
            OfferEditsOfOtherEditors(UnsavedEdits, PreferredChatDirectory, OwnFile);
            if (const std::string Paths = ListWaitingWindowEdits(ChatDirectory, Game, TargetRuntime); !Paths.empty()) {
                Impl->Editor.ShowStatus(Impl->Editor.Translate("editor.status.window_edits_wait", {{"paths", Paths}}));
                PLANA_LOG_WARN("Unsaved edits of a window that crashed wait in {}", Paths);
            }
        }
    }
    Commands.SetPersonPresent(true);
    TargetRuntime.SetViewerCameraEnabled(Impl->IsViewerCameraUsed());

    if (render::Renderer* const Renderer = TargetRuntime.TryGetRenderer(); Renderer != nullptr) {
        Impl->UiLinearSampler = Renderer->GetDevice().CreateSampler(
            rhi::SamplerDescription{
                .LinearFilter = true,
                .LinearMipFilter = false,
                .AddressClamp = true,
                .DebugName = "EditorLinearClampSampler",
            }
        );
        Renderer->SetViewportCompositionMode(true);
    }
    Impl->ContentBrowser = std::make_unique<ContentBrowserPanel>(
        Commands,
        Impl->Editor.Shell,
        Impl->UiLinearSampler,
        Config.EditorExecutablePath,
        Impl->Layout.EngineContentShown,
        [this](const std::string& Path) {
            Impl->PickScene(Path);
        }
    );
    Impl->Dialog.StartPictures(Impl->UiLinearSampler, Config.EditorExecutablePath);

    TargetRuntime.GetPlatform().SetFullScreenKeyEnabled(false);
    Impl->InputCallbackId = TargetRuntime.RegisterFrameHook(
        runtime::FrameHookPoint::BeforeTicks,
        [this](const runtime::FrameContext& Frame) {
            Impl->OnInputStage(Frame);
        }
    );
    Impl->BeforeRenderCallbackId = TargetRuntime.RegisterFrameHook(
        runtime::FrameHookPoint::BeforeRender,
        [this](const runtime::FrameContext& Context) {
            Impl->OnBeforeRender(Context);
        }
    );

    Impl->BetweenFramesCallbackId = TargetRuntime.RegisterFrameBoundaryHook([this] {
        Impl->SwapGameCodeIfBuilt();
        Impl->CaptureIfAsked();
    });

    Impl->Initialized = true;
    PLANA_LOG_INFO("Initialized EditorSession");
    return true;
}

void EditorSession::Shutdown() {
    if (!Impl || !Impl->Initialized) {
        return;
    }

    Impl->Relaunch.Stop();
    Impl->EndPointerDrag();
    Impl->RememberLayout();
    Impl->Editor.Commands->SetPersonPresent(false);
    Impl->Editor.Commands->GetUnsavedEditsFile().Close();
    if (Impl->ChatPanel != nullptr) {
        Impl->ChatPanel->Shutdown();
        Impl->ChatPanel.reset();
    }
    Impl->ContentBrowser.reset();
    Impl->Dialog.StopPictures();

    if (Impl->Editor.RuntimePtr != nullptr) {
        Impl->Editor.RuntimePtr->GetPlatform().SetCloseAsks(false);
        Impl->Editor.RuntimePtr->UnregisterFrameHook(Impl->InputCallbackId);
        Impl->Editor.RuntimePtr->UnregisterFrameHook(Impl->BeforeRenderCallbackId);
        Impl->Editor.RuntimePtr->UnregisterFrameBoundaryHook(Impl->BetweenFramesCallbackId);
        Impl->InputCallbackId = 0;
        Impl->BeforeRenderCallbackId = 0;
        Impl->BetweenFramesCallbackId = 0;
        Impl->Editor.Shell.Shutdown();
        Impl->SetImmersive(false);
        Impl->Editor.RuntimePtr->GetPlatform().SetFullScreenKeyEnabled(true);
        Impl->Editor.RuntimePtr->SetFreeCameraEnabled(true);
        Impl->Editor.RuntimePtr->SetViewerCameraEnabled(false);
        Impl->Editor.RuntimePtr->SetSimulationInputSuppressed(false);
        Impl->Editor.RuntimePtr->SetGameViewArea(runtime::GameViewArea{});
        Impl->Editor.RuntimePtr->SetSimulationPaused(false);
        if (Impl->Editor.RuntimePtr->TryGetRenderer() != nullptr &&
            Impl->Editor.RuntimePtr->TryGetRenderer()->IsInitialized()) {
            Impl->Editor.RuntimePtr->TryGetRenderer()->SetSelectedEntityIds({});
            Impl->Editor.RuntimePtr->TryGetRenderer()->SetViewportCompositionMode(false);
            if (Impl->UiLinearSampler.IsValid()) {
                Impl->Editor.RuntimePtr->TryGetRenderer()->GetDevice().DestroySampler(Impl->UiLinearSampler);
                Impl->UiLinearSampler = {};
            }
        }
    }

    Impl->Editor.RuntimePtr = nullptr;
    Impl->Editor.Commands = nullptr;
    Impl->Initialized = false;
}

bool EditorSession::IsInitialized() const noexcept {
    return Impl && Impl->Initialized;
}

void EditorSession::SelectEntity(world::EntityId Entity) noexcept {
    if (Impl) {
        Impl->Editor.Selection.Set(Entity);
    }
}

world::EntityId EditorSession::GetSelectedEntity() const noexcept {
    return Impl ? Impl->Editor.Selection.GetActive() : world::EntityId{};
}

std::span<const world::EntityId> EditorSession::GetSelectedEntities() const noexcept {
    return Impl ? Impl->Editor.Selection.GetAll() : std::span<const world::EntityId>{};
}

std::vector<std::string> EditorSession::ListLoadableScenes() const {
    return Impl ? Impl->ListLoadableScenes() : std::vector<std::string>{};
}

core::Result<void> EditorSession::RequestSceneHandoff(std::string_view ScenePath) {
    if (!Impl) {
        return core::Fail(core::ErrorCode::Refused, "Editor session is not initialized");
    }
    core::Result<void> Requested = Impl->RequestSceneHandoff(ScenePath);
    Impl->ShowFailure(Requested);
    return Requested;
}

std::vector<GameProjectScene> EditorSession::ListOtherProjectScenes() const {
    return Impl ? Impl->ListOtherProjectScenes() : std::vector<GameProjectScene>{};
}

core::Result<void> EditorSession::RequestSceneHandoff(std::string_view ScenePath, std::string_view GameModule) {
    if (!Impl) {
        return core::Fail(core::ErrorCode::Refused, "Editor session is not initialized");
    }
    core::Result<void> Requested = Impl->RequestSceneHandoff(ScenePath, GameModule);
    Impl->ShowFailure(Requested);
    return Requested;
}

core::Result<void> EditorSession::LoadScene(std::string_view LogicalOrPhysicalPath) {
    if (!Impl || !Impl->Initialized) {
        return core::Fail(core::ErrorCode::Refused, "Editor session is not initialized");
    }
    core::Result<void> Loaded = Impl->LoadSceneAndResetSelection(LogicalOrPhysicalPath);
    Impl->ShowFailure(Loaded);
    return Loaded;
}

EditorPlayState EditorSession::GetPlayState() const noexcept {
    if (!Impl || !Impl->Initialized) {
        return EditorPlayState::Editing;
    }
    return Impl->CurrentPlayState();
}

void EditorSession::FocusViewport() noexcept {
    if (Impl && Impl->Initialized) {
        Impl->ViewportFocused = true;
    }
}

bool EditorSession::IsViewportFocused() const noexcept {
    return Impl && Impl->ViewportFocused;
}

std::string EditorSession::GetStatusText() const {
    return Impl ? Impl->Editor.Shell.GetResource().Status : std::string();
}

void EditorSession::ShowOutcome(const core::Result<std::string>& Outcome) {
    if (!Impl || !Impl->Initialized) {
        return;
    }
    if (Outcome) {
        Impl->Editor.ShowStatus(*Outcome);
    } else {
        Impl->Editor.ShowError(Outcome.error().Message);
    }
}

std::optional<ui::UiNodeRect> EditorSession::FindShellNode(std::string_view Name) const {
    return Impl ? Impl->Editor.Shell.FindNode(Name) : std::nullopt;
}

bool EditorSession::IsImmersive() const noexcept {
    return Impl && Impl->Immersive;
}

bool EditorSession::IsPreferencesOpen() const noexcept {
    return Impl && Impl->Editor.OpenWindow == EditorWindow::Preferences;
}

bool EditorSession::IsProjectSettingsOpen() const noexcept {
    return Impl && Impl->Editor.OpenWindow == EditorWindow::ProjectSettings;
}

bool EditorSession::IsHelpOpen() const noexcept {
    return Impl && Impl->Editor.OpenWindow == EditorWindow::Help;
}

std::vector<ShortcutInfo> EditorSession::ListShortcuts() const {
    std::vector<ShortcutInfo> Rows;
    if (Impl) {
        for (usize Row = 0; Row < EditorShortcuts.size(); ++Row) {
            const EditorShortcut& Shortcut = EditorShortcuts[Row];
            Rows.push_back(
                {.Name = std::string(Shortcut.Name),
                 .Keys = KeyChordLabel(Impl->Editor.Preferences.Keys.GetChord(Row)),
                 .Action = Impl->Editor.Translate(Shortcut.Action)}
            );
        }
    }
    return Rows;
}

u64 EditorSession::GetBuiltFrames() const noexcept {
    return Impl ? Impl->BuiltFrames : 0ULL;
}

usize EditorSession::CountShownPrefabThumbnails() const noexcept {
    return (Impl && Impl->ContentBrowser != nullptr) ? Impl->ContentBrowser->CountShownThumbnails() : 0u;
}

void EditorSession::BringContentBrowserToFront() noexcept {
    if (Impl) {
        Impl->Editor.Shell.SelectPage("page_content_browser");
    }
}

bool EditorSession::IsContentBrowserShown() const noexcept {
    return Impl && Impl->ContentBrowser != nullptr && Impl->ContentBrowser->IsShowingContents();
}

bool EditorSession::HasListedContentFiles() const noexcept {
    return Impl && Impl->ContentBrowser != nullptr && Impl->ContentBrowser->HasListedFiles();
}

bool EditorSession::IsAiChatConnected() const noexcept {
    return Impl && Impl->ChatPanel != nullptr && Impl->ChatPanel->IsConnected();
}

u64 EditorSession::GetSavedOperationsCount() const noexcept {
    return Impl ? Impl->SavedOperationsCount : 0ULL;
}

}  // namespace plana::editor
