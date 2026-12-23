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
    if (!Initialized || RuntimePtr == nullptr || RuntimePtr->TryGetRenderer() == nullptr) {
        return;
    }

    Selection.ForgetDead(RuntimePtr->GetWorld());
    const bool HasFocus = RuntimePtr->GetPlatform().HasWindowFocus();
    if (const bool HadFocus = std::exchange(HadWindowFocus, HasFocus); HasFocus && !HadFocus) {
        ReadPreferences();
    }
    AskAboutLeftoverEdits();
    UpdateImports();
    if (RuntimePtr->GetPlatform().TakeCloseRequest()) {
        AskAboutUnsaved(true, [this] {
            RuntimePtr->GetPlatform().RequestQuit();
        });
    }
    for (const ui::UiRequestedAction& Action : std::exchange(PendingShellActions, {})) {
        if (!Shell.RunLayoutAction(Action) && !RunPanelAction(Action)) {
            RunShellAction(Action);
        }
    }
    if (!PointerDown) {
        EndPointerDrag();
        Timeline.EndDrag();
    }
    UpdateRecording();
    UpdateShellState(FrameContext.FrameDeltaSec);
    const bool BottomShown = Shell.GetResource().BottomPanelShown;
    const core::StringId BottomTab = Shell.GetSelectedTab("tools");
    if (BottomShown && BottomTab == "output_log"_id) {
        UpdateOutputLogRows();
    }
    UnsavedChanges.Update(*Commands, Shell.GetResource(), BottomShown && BottomTab == "changes"_id);

    const platform::InputFrame Keys = std::exchange(FrameKeys, {});
    const bool Typing = IsTyping();
    const bool GamePlaysWithInput = GameHasInput();
    // While the right mouse button flies the viewer camera, the keys that move it are not shortcuts.
    const bool Flying = !GamePlaysWithInput && Keys.IsKeyDown(platform::KeyCode::MouseRight);
    const bool Capturing = TakeCapturedKey(Keys) || TakeAddedKey(Keys);
    for (usize Row = 0; Row < EditorShortcuts.size(); ++Row) {
        const EditorShortcut& Shortcut = EditorShortcuts[Row];
        const KeyChord Chord = Preferences.Keys.GetChord(Row);
        const bool Blocked = Typing || Dialog != EditorDialog::None;
        const bool Allowed = !Capturing && (!Blocked || Shortcut.InTextInput) &&
            (!GamePlaysWithInput || Shortcut.WhileGameHasInput) && !(Flying && IsPlainChord(Chord));
        const bool Fired = Shortcut.Repeat ? ShortcutRepeats[Row].Fires(Keys, Chord, FrameContext.FrameDeltaSec)
                                           : WasChordPressed(Keys, Chord);
        if (Allowed && Fired) {
            RunCommand(Shortcut.Command);
        }
    }
    const bool Running = !RuntimePtr->IsSimulationPaused();
    if (Running && !WasRunning) {
        Selection.Clear();
        InitialSelectionDone = true;
    }
    WasRunning = Running;
    RuntimePtr->SetViewerCameraEnabled(IsViewerCameraUsed());

    world::World& WorldRef = RuntimePtr->GetWorld();
    std::vector<u64> Outlined;
    for (const world::EntityId Entity : Selection.GetAll()) {
        if (WorldRef.IsAlive(Entity)) {
            Outlined.push_back(Entity.Pack64());
        }
    }
    RuntimePtr->TryGetRenderer()->SetSelectedEntityIds(std::move(Outlined));

    // Immersive, the shell shows only the 3D view.
    const render::Renderer& Renderer = *RuntimePtr->TryGetRenderer();
    Shell.GetResource().Immersive = Immersive;
    // The conversation and the Output Log follow new rows while they are scrolled to their end.
    const bool ChatRowToggled = ChatPanel != nullptr && ChatPanel->TakeRowToggled();
    const bool ChatAtEnd = !ChatRowToggled && Shell.IsScrolledToEnd("chat_rows");
    const bool LogAtEnd = Shell.IsScrolledToEnd("output_log_rows");
    Shell.Update(FrameContext.FrameDeltaSec, Renderer.GetTargetWidth(), Renderer.GetTargetHeight());
    if (ChatAtEnd) {
        Shell.ScrollToEnd("chat_rows");
    }
    if (LogAtEnd) {
        Shell.ScrollToEnd("output_log_rows");
    }
    PlaceViewport();
    core::UiDrawList DrawList = Shell.GetDrawList();
    DrawGizmo(DrawList);
    RuntimePtr->TryGetRenderer()->SetUiDrawList(render::UiDrawLayer::Tools, std::move(DrawList));
    ++BuiltFrames;
    Commands->KeepUnsavedEdits(std::chrono::steady_clock::now());
}

AiChatContextInfo EditorSession::ImplState::MakeChatContext() const {
    AiChatContextInfo Info;
    Info.GameProject = std::string(GetActiveGameName());
    Info.ScenePath = RuntimePtr->GetLoadedScenePath();
    if (const world::EntityId PrefabRoot = RuntimePtr->FindOpenPrefabRoot(); PrefabRoot.IsValid()) {
        Info.PrefabRootUuid = RuntimePtr->GetWorld().GetUuid(PrefabRoot).ToString();
    }
    Info.ParticleEffectOpen = !EffectPath.empty();
    Info.SelectedEmitter = SelectedEmitter;
    Info.SimTick = RuntimePtr->GetStats().SimTicksExecuted;
    Info.SimulationPaused = RuntimePtr->IsSimulationPaused();
    Info.PlaySpeed = RuntimePtr->GetPlaySpeed();
    const world::World& WorldRef = RuntimePtr->GetWorld();
    for (const world::EntityId Entity : Selection.GetAll()) {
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
    if (!Initialized || RuntimePtr == nullptr) {
        return;
    }
    // Before the ticks, so an edit that makes one crash is already kept.
    const auto Now = std::chrono::steady_clock::now();
    Commands->KeepUnsavedEdits(Now);
    Relaunch.Update(RuntimePtr->GetLoadedScenePath(), Now);
    // Before the runtime takes the frame's input from an Editor that does not give it to the game; the buttons
    // and shortcuts run with the frame's UI (OnBeforeRender).
    if (Dialog != EditorDialog::None) {
        // Escape cancels the dialog and Enter confirms it, unless Enter ends typing in its field (which asks for
        // the field's action itself).
        if (Frame.Input.WasKeyPressed(platform::KeyCode::Escape)) {
            PendingShellActions.push_back(ui::UiRequestedAction{.Action = "editor.dialog_cancel"_id});
        } else if (Frame.Input.WasKeyPressed(platform::KeyCode::Enter) && !Shell.IsEditingText()) {
            PendingShellActions.push_back(ui::UiRequestedAction{.Action = "editor.dialog_confirm"_id});
        }
        MoveDialogPick(Frame.Input);
    } else if (
        OpenWindow != EditorWindow::None && !CapturingKey.has_value() && !GameHasInput() && !Shell.IsEditingText() &&
        WasChordPressed(Frame.Input, KeyChord{.Key = platform::KeyCode::Escape})
    ) {
        PendingShellActions.push_back(ui::UiRequestedAction{.Action = "editor.window_close"_id});
    }
    if (!Immersive) {
        std::vector<ui::UiRequestedAction> Pressed = Shell.HandleInput(Frame.Input);
        PendingShellActions.insert(PendingShellActions.end(), Pressed.begin(), Pressed.end());
    }
    PointerDown = Frame.Input.IsKeyDown(platform::KeyCode::MouseLeft);
    ScrollTimeline(Frame.Input);
    FrameKeys.KeysDownMask = Frame.Input.KeysDownMask;
    FrameKeys.AddKeyTransitions(Frame.Input);
    UpdateViewportFocus(Frame.Input);
    UpdateViewportPointer(Frame.Input);
    // A chord the Editor takes over the game or the free camera must not also reach them (Ctrl+S flies back, Shift+F1
    // is the game's F1).
    bool EditorChordHeld = false;
    for (usize Row = 0; Row < EditorShortcuts.size(); ++Row) {
        const EditorShortcut& Shortcut = EditorShortcuts[Row];
        const bool TakesKey =
            Shortcut.WhileGameHasInput || (!GameHasInput() && Shortcut.Command == ShortcutCommand::SaveScene);
        EditorChordHeld = EditorChordHeld || (TakesKey && IsChordHeld(Frame.Input, Preferences.Keys.GetChord(Row)));
    }
    const bool SuppressSimInput = !ViewportFocused || IsTyping() || EditorChordHeld;
    RuntimePtr->SetSimulationInputSuppressed(SuppressSimInput);
    RuntimePtr->SetFreeCameraEnabled(!SuppressSimInput);
    RuntimePtr->SetViewerCameraEnabled(IsViewerCameraUsed());
    world::World& WorldRef = RuntimePtr->GetWorld();
    const world::EntityId PrefabRoot = RuntimePtr->FindOpenPrefabRoot();
    for (const world::EntityId Entity : Selection.GetAll()) {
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

    if (const core::Result<void> ShellUp = Impl->Shell.Initialize(TargetRuntime); !ShellUp) {
        PLANA_LOG_ERROR("Editor shell: {}", ShellUp.error().Message);
        Impl->Shell.Shutdown();
        return false;
    }
    Impl->Commands = &Commands;
    Impl->RuntimePtr = &TargetRuntime;
    TargetRuntime.GetPlatform().SetCloseAsks(true);
    Impl->ShownTuningRevisions.clear();
    Impl->Config = Config;
    Impl->PauseIfEditorStart();
    ShowDefaultEditorGuides(TargetRuntime);
    Impl->BuiltFrames = 0;
    Impl->MenuOpen = false;
    Impl->SavedOperationsCount = 0;
    Impl->FrameKeys = {};
    Impl->ShortcutRepeats = {};
    Impl->OpenWindow = ImplState::EditorWindow::None;
    Impl->PreferencesFile = platform::Utf8ToPath(Config.PreferencesFile);
    Impl->ReadPreferences();
    Impl->DirtyTuningDomains.clear();

    ClaimedAiChatDirectory StateDirectory = ClaimAiChatStateDirectory(
        Config.AiChatStateDirectory.empty() ? GetDefaultAiChatStateDirectory()
                                            : platform::Utf8ToPath(Config.AiChatStateDirectory)
    );
    if (Config.KeepUnsavedEdits) {
        Commands.GetUnsavedEditsFile().Open(
            GetUnsavedEditsPath(StateDirectory.Directory, Impl->GetActiveGameName(), Commands.GetRuntime())
        );
    }
    if (Config.RelaunchAfterCrash) {
        Impl->Relaunch.Start(
            platform::PathToUtf8(StateDirectory.Directory),
            Config.AgentPort,
            Config.CrashedProcess.has_value(),
            std::chrono::steady_clock::now()
        );
    }
    Impl->ReturnsFromCrash = Config.CrashedProcess.has_value();
    Impl->ChatPanel = std::make_unique<AiChatPanel>(
        Commands,
        std::move(StateDirectory),
        Config.AgentPort,
        Config.ConnectAiChatAtStart,
        Config.GameLibrary,
        Config.CrashedProcess
    );
    TargetRuntime.SetViewerCameraEnabled(Impl->IsViewerCameraUsed());
    const std::string& LoadedPath = TargetRuntime.GetLoadedScenePath();
    Impl->SetScenePathText(LoadedPath.empty() ? std::string_view("engine://scenes/untitled.scene.json") : LoadedPath);

    rhi::Device& Device = TargetRuntime.TryGetRenderer()->GetDevice();
    Impl->UiLinearSampler = Device.CreateSampler(
        rhi::SamplerDescription{
            .LinearFilter = true,
            .LinearMipFilter = false,
            .AddressClamp = true,
            .DebugName = "EditorLinearClampSampler",
        }
    );
    Impl->ContentBrowser =
        std::make_unique<ContentBrowserPanel>(Commands, Impl->UiLinearSampler, Config.EditorExecutablePath);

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
    Impl->Commands->GetUnsavedEditsFile().Close();
    if (Impl->ChatPanel != nullptr) {
        Impl->ChatPanel->Shutdown();
        Impl->ChatPanel.reset();
    }
    Impl->ContentBrowser.reset();

    if (Impl->RuntimePtr != nullptr) {
        Impl->RuntimePtr->GetPlatform().SetCloseAsks(false);
        Impl->RuntimePtr->UnregisterFrameHook(Impl->InputCallbackId);
        Impl->RuntimePtr->UnregisterFrameHook(Impl->BeforeRenderCallbackId);
        Impl->RuntimePtr->UnregisterFrameBoundaryHook(Impl->BetweenFramesCallbackId);
        Impl->InputCallbackId = 0;
        Impl->BeforeRenderCallbackId = 0;
        Impl->BetweenFramesCallbackId = 0;
        Impl->Shell.Shutdown();
        Impl->SetImmersive(false);
        Impl->RuntimePtr->GetPlatform().SetFullScreenKeyEnabled(true);
        Impl->RuntimePtr->SetFreeCameraEnabled(true);
        Impl->RuntimePtr->SetViewerCameraEnabled(false);
        Impl->RuntimePtr->SetSimulationInputSuppressed(false);
        Impl->RuntimePtr->SetSimulationPaused(false);
        if (Impl->RuntimePtr->TryGetRenderer() != nullptr && Impl->RuntimePtr->TryGetRenderer()->IsInitialized()) {
            Impl->RuntimePtr->TryGetRenderer()->SetSelectedEntityIds({});
            Impl->RuntimePtr->TryGetRenderer()->SetViewportCompositionMode(false);
            if (Impl->UiLinearSampler.IsValid()) {
                Impl->RuntimePtr->TryGetRenderer()->GetDevice().DestroySampler(Impl->UiLinearSampler);
                Impl->UiLinearSampler = {};
            }
        }
    }

    Impl->RuntimePtr = nullptr;
    Impl->Commands = nullptr;
    Impl->Initialized = false;
}

bool EditorSession::IsInitialized() const noexcept {
    return Impl && Impl->Initialized;
}

void EditorSession::SelectEntity(world::EntityId Entity) noexcept {
    if (Impl) {
        Impl->Selection.Set(Entity);
    }
}

world::EntityId EditorSession::GetSelectedEntity() const noexcept {
    return Impl ? Impl->Selection.GetActive() : world::EntityId{};
}

std::span<const world::EntityId> EditorSession::GetSelectedEntities() const noexcept {
    return Impl ? Impl->Selection.GetAll() : std::span<const world::EntityId>{};
}

void EditorSession::SetScenePath(std::string_view LogicalOrPhysicalPath) noexcept {
    if (Impl) {
        Impl->SetScenePathText(LogicalOrPhysicalPath);
    }
}

std::string EditorSession::GetScenePath() const {
    return Impl ? std::string(Impl->ScenePathBuffer.data()) : std::string{};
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
    return Impl ? Impl->Shell.FindNode(Name) : std::nullopt;
}

bool EditorSession::IsImmersive() const noexcept {
    return Impl && Impl->Immersive;
}

bool EditorSession::IsPreferencesOpen() const noexcept {
    return Impl && Impl->OpenWindow == ImplState::EditorWindow::Preferences;
}

bool EditorSession::IsHelpOpen() const noexcept {
    return Impl && Impl->OpenWindow == ImplState::EditorWindow::Help;
}

std::vector<ShortcutInfo> EditorSession::ListShortcuts() const {
    std::vector<ShortcutInfo> Rows;
    if (Impl) {
        for (usize Row = 0; Row < EditorShortcuts.size(); ++Row) {
            const EditorShortcut& Shortcut = EditorShortcuts[Row];
            Rows.push_back(
                {.Name = std::string(Shortcut.Name),
                 .Keys = KeyChordLabel(Impl->Preferences.Keys.GetChord(Row)),
                 .Action = Shortcut.Action}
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
        Impl->Shell.SelectPage("page_content_browser");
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
