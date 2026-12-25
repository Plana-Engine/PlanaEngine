#include "plana/editor/EditorApp.h"

#include <chrono>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "EditorSessionState.h"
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

// A box and axes where a selected entity draws no mesh to outline.
void MarkUndrawnEntity(world::World& WorldRef, world::EntityId Entity) {
    const bool HasRenderableMesh = WorldRef.TryGet<world::MeshComponent>(Entity) != nullptr ||
        (WorldRef.TryGet<world::CameraComponent>(Entity) != nullptr &&
         WorldRef.GetTuning<world::DebugDrawParams>().Cameras);
    if (!HasRenderableMesh) {
        if (const auto* Transform = WorldRef.TryGet<world::TransformComponent>(Entity); Transform != nullptr) {
            WorldRef.GetDebugDraw().AddWireBox(
                Transform->Position,
                core::Vec3{0.35f, 0.35f, 0.35f},
                Transform->Rotation,
                core::Vec4{1.0f, 0.58f, 0.10f, 0.95f},
                false,
                1
            );
            WorldRef.GetDebugDraw().AddWorldAxes(Transform->Position, 0.65f, false, 1);
        }
    }
}

// A prefab's or an effect's own window has a file of its own, so its edits wait until that file is opened again.
[[nodiscard]] std::filesystem::path GetUnsavedEditsPath(
    const std::filesystem::path& ChatDirectory,
    std::string_view GameName,
    const runtime::Runtime& Engine
) {
    const std::string_view Game = GameName.empty() ? std::string_view("engine") : GameName;
    if (!Engine.IsPreviewStageShown()) {
        return ChatDirectory / std::format("unsaved_edits_{}.json", Game);
    }
    return ChatDirectory.parent_path() / "unsaved_window_edits" /
        std::format("{}_{:016x}.json", Game, core::HashString64(Engine.GetLoadedScenePath()));
}

}  // namespace

void EditorSession::ImplState::OnBeforeRender(const runtime::FrameContext& FrameContext) {
    PLANA_PROFILE_SCOPE("EditorSession::OnBeforeRender");
    if (!Initialized || Editor.RuntimePtr == nullptr || Editor.RuntimePtr->TryGetRenderer() == nullptr) {
        return;
    }

    Editor.Selection.ForgetDead(Editor.RuntimePtr->GetWorld());
    const bool HasFocus = Editor.RuntimePtr->GetPlatform().HasWindowFocus();
    if (const bool HadFocus = std::exchange(HadWindowFocus, HasFocus); HasFocus && !HadFocus) {
        PreferencesWindow.Read();
    }
    AskAboutLeftoverEdits();
    UpdateImports();
    if (Editor.RuntimePtr->GetPlatform().TakeCloseRequest()) {
        AskAboutUnsaved(agent::WorkLostBy::Quitting, [this] {
            Editor.RuntimePtr->GetPlatform().RequestQuit();
        });
    }
    RunActions(std::exchange(PendingShellActions, {}));
    if (!PointerDown) {
        EndPointerDrag();
        Timeline.EndDrag();
    }
    UpdateRecording();
    UpdateShellState(FrameContext.FrameDeltaSec);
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
        const bool Blocked = Typing || Dialog.IsOpen();
        const bool Allowed = !Capturing && (!Blocked || Shortcut.InTextInput) &&
            (!GamePlaysWithInput || Shortcut.WhileGameHasInput) && !(Flying && IsPlainChord(Chord));
        const bool Fired = Shortcut.Repeat ? ShortcutRepeats[Row].Fires(Keys, Chord, FrameContext.FrameDeltaSec)
                                           : WasChordPressed(Keys, Chord);
        if (Allowed && Fired) {
            RunCommand(Shortcut.Command);
        }
    }
    const bool Running = !Editor.RuntimePtr->IsSimulationPaused();
    if (Running && !WasRunning) {
        Editor.Selection.Clear();
        Outliner.SelectFirstEntity(false);
    }
    WasRunning = Running;
    Editor.RuntimePtr->SetViewerCameraEnabled(IsViewerCameraUsed());

    world::World& WorldRef = Editor.RuntimePtr->GetWorld();
    std::vector<u64> Outlined;
    for (const world::EntityId Entity : ListMarkedEntities()) {
        if (WorldRef.IsAlive(Entity)) {
            Outlined.push_back(Entity.Pack64());
        }
    }
    Editor.RuntimePtr->TryGetRenderer()->SetSelectedEntityIds(std::move(Outlined));

    // Immersive, the shell shows only the 3D view.
    const render::Renderer& Renderer = *Editor.RuntimePtr->TryGetRenderer();
    Editor.Shell.GetResource().Immersive = Immersive;
    // The conversation and the Output Log follow new rows while they are scrolled to their end.
    const bool ChatRowToggled = ChatPanel != nullptr && ChatPanel->TakeRowToggled();
    const bool ChatAtEnd = !ChatRowToggled && Editor.Shell.IsScrolledToEnd("chat_rows");
    const bool LogAtEnd = Editor.Shell.IsScrolledToEnd("output_log_rows");
    Editor.Shell.Update(FrameContext.FrameDeltaSec, Renderer.GetTargetWidth(), Renderer.GetTargetHeight());
    if (ChatAtEnd) {
        Editor.Shell.ScrollToEnd("chat_rows");
    }
    if (LogAtEnd) {
        Editor.Shell.ScrollToEnd("output_log_rows");
    }
    PlaceViewport();
    core::UiDrawList DrawList = Editor.Shell.GetDrawList();
    DrawGizmo(DrawList);
    Editor.RuntimePtr->TryGetRenderer()->SetUiDrawList(render::UiDrawLayer::Tools, std::move(DrawList));
    ++BuiltFrames;
    Editor.Commands->KeepUnsavedEdits(std::chrono::steady_clock::now());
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
    Editor.Commands->KeepUnsavedEdits(Now);
    Relaunch.Update(Editor.RuntimePtr->GetLoadedScenePath(), Now);
    // Before the runtime takes the frame's input from an Editor that does not give it to the game; the buttons
    // and shortcuts run with the frame's UI (OnBeforeRender).
    if (Dialog.IsOpen()) {
        // Escape cancels the dialog and Enter confirms it, unless Enter ends typing in its field (which asks for
        // the field's action itself).
        if (Frame.Input.WasKeyPressed(platform::KeyCode::Escape)) {
            PendingShellActions.push_back(ui::UiRequestedAction{.Action = "editor.dialog_cancel"_id});
        } else if (Frame.Input.WasKeyPressed(platform::KeyCode::Enter) && !Editor.Shell.IsEditingText()) {
            PendingShellActions.push_back(ui::UiRequestedAction{.Action = "editor.dialog_confirm"_id});
        }
        Dialog.MovePick(Frame.Input);
    } else if (EntityLinks.IsWaitingForClick() && Frame.Input.WasKeyPressed(platform::KeyCode::Escape)) {
        EntityLinks.StopWaiting();
    } else if (
        Editor.OpenWindow != EditorWindow::None && !PreferencesWindow.IsWaitingForKey() &&
        !ProjectSettings.IsWaitingForKey() && !GameHasInput() && !Editor.Shell.IsEditingText() &&
        WasChordPressed(Frame.Input, KeyChord{.Key = platform::KeyCode::Escape})
    ) {
        PendingShellActions.push_back(ui::UiRequestedAction{.Action = "editor.window_close"_id});
    }
    if (!Immersive) {
        std::vector<ui::UiRequestedAction> Pressed = Editor.Shell.HandleInput(Frame.Input);
        PendingShellActions.insert(PendingShellActions.end(), Pressed.begin(), Pressed.end());
    }
    PointerDown = Frame.Input.IsKeyDown(platform::KeyCode::MouseLeft);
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
    const bool SuppressSimInput = !ViewportFocused || IsTyping() || EditorChordHeld;
    Editor.RuntimePtr->SetSimulationInputSuppressed(SuppressSimInput);
    Editor.RuntimePtr->SetFreeCameraEnabled(!SuppressSimInput);
    Editor.RuntimePtr->SetViewerCameraEnabled(IsViewerCameraUsed());
    world::World& WorldRef = Editor.RuntimePtr->GetWorld();
    const world::EntityId PrefabRoot = Editor.RuntimePtr->FindOpenPrefabRoot();
    for (const world::EntityId Entity : ListMarkedEntities()) {
        if (WorldRef.IsAlive(Entity) && Entity != PrefabRoot) {
            MarkUndrawnEntity(WorldRef, Entity);
        }
    }
}

EditorSession::EditorSession()
    : Impl(std::make_unique<ImplState>()) {}

EditorSession::~EditorSession() {
    Shutdown();
}

bool EditorSession::Initialize(agent::EditorCommandRegistry& Commands, const EditorConfig& Config) {
    if (Impl->Initialized) {
        return true;
    }
    runtime::Runtime& TargetRuntime = Commands.GetRuntime();
    if (!TargetRuntime.IsInitialized() || TargetRuntime.TryGetRenderer() == nullptr) {
        PLANA_LOG_ERROR("EditorSession requires an initialized Runtime with GPU Renderer");
        return false;
    }

    if (const core::Result<void> ShellUp = Impl->Editor.Shell.Initialize(TargetRuntime); !ShellUp) {
        PLANA_LOG_ERROR("Editor shell: {}", ShellUp.error().Message);
        Impl->Editor.Shell.Shutdown();
        return false;
    }
    Impl->Editor.Commands = &Commands;
    Impl->Editor.RuntimePtr = &TargetRuntime;
    TargetRuntime.GetPlatform().SetCloseAsks(true);
    Impl->Config = Config;
    Impl->PauseIfEditorStart();
    ShowDefaultEditorGuides(TargetRuntime);
    Impl->BuiltFrames = 0;
    Impl->MenuOpen = false;
    Impl->SavedOperationsCount = 0;
    Impl->FrameKeys = {};
    Impl->ShortcutRepeats = {};
    Impl->Editor.OpenWindow = EditorWindow::None;
    Impl->ProjectSettings.StopWaitingForKey();
    Impl->PreferencesWindow.Start(platform::Utf8ToPath(Config.PreferencesFile), Config.OsLanguages);

    ClaimedAiChatDirectory StateDirectory = ClaimAiChatStateDirectory(
        Config.AiChatStateDirectory.empty() ? GetDefaultAiChatStateDirectory()
                                            : platform::Utf8ToPath(Config.AiChatStateDirectory)
    );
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
        Impl->Editor.Shell
    );
    // After the chat, which goes on in the scene the Editor restarted in.
    if (Config.KeepUnsavedEdits) {
        agent::UnsavedEditsFile& UnsavedEdits = Commands.GetUnsavedEditsFile();
        UnsavedEdits.Open(GetUnsavedEditsPath(ChatDirectory, Impl->GetActiveGameName(), TargetRuntime));
        if (Impl->ChatPanel->WentOnAfterRestart()) {
            UnsavedEdits.TakeLeftoverAsLive();
        }
    }
    Commands.SetPersonPresent(true);
    TargetRuntime.SetViewerCameraEnabled(Impl->IsViewerCameraUsed());

    rhi::Device& Device = TargetRuntime.TryGetRenderer()->GetDevice();
    Impl->UiLinearSampler = Device.CreateSampler(
        rhi::SamplerDescription{
            .LinearFilter = true,
            .LinearMipFilter = false,
            .AddressClamp = true,
            .DebugName = "EditorLinearClampSampler",
        }
    );
    Impl->ContentBrowser = std::make_unique<ContentBrowserPanel>(
        Commands,
        Impl->Editor.Shell,
        Impl->UiLinearSampler,
        Config.EditorExecutablePath
    );
    Impl->Dialog.StartPictures(Impl->UiLinearSampler, Config.EditorExecutablePath);

    TargetRuntime.TryGetRenderer()->SetViewportCompositionMode(true);
    Impl->Immersive = false;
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

std::optional<platform::ProcessLaunchRequest> EditorSession::TakePendingHandoff() {
    if (!Impl) {
        return std::nullopt;
    }
    return std::exchange(Impl->PendingHandoff, std::nullopt);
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

bool EditorSession::IsAiChatConnected() const noexcept {
    return Impl && Impl->ChatPanel != nullptr && Impl->ChatPanel->IsConnected();
}

u64 EditorSession::GetSavedOperationsCount() const noexcept {
    return Impl ? Impl->SavedOperationsCount : 0ULL;
}

}  // namespace plana::editor
