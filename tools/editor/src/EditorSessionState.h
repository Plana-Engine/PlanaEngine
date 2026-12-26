#pragma once

// Private state of plana::editor::EditorSession (PIMPL), shared by the files that implement it, one per job:
// EditorApp.cpp (the public API and the frame hooks), EditorSessionScenes.cpp (scene files and reopening in
// another game), EditorSessionCommands.cpp (play control and shortcut commands), EditorSessionMenus.cpp (the
// shell's menus), EditorSessionCreate.cpp (the Create menu), EditorSessionActions.cpp (what answers each action of the
// shell's screens), EditorSessionDialogs.cpp,
// EditorSessionFields.cpp (editing fields in the pages that list them), EditorSessionViewport.cpp (the 3D view) and
// EditorSessionGizmo.cpp (selecting and moving entities in it) and EditorSessionParticles.cpp (an open particle effect
// and recording). What only one panel uses is in the panel's class, not here. Only the Editor's own sources include
// this.

#include <array>
#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "AiChatPanel.h"
#include "ChangesPanel.h"
#include "ContentBrowser.h"
#include "CrashRelaunch.h"
#include "DetailsPanel.h"
#include "DialogPanel.h"
#include "EditorContext.h"
#include "EditorLayout.h"
#include "EntityLinkPicker.h"
#include "EnvironmentMixerPanel.h"
#include "FieldRows.h"
#include "FileImports.h"
#include "HelpPanel.h"
#include "OutlinerPanel.h"
#include "OutputLogPanel.h"
#include "ParticlePanel.h"
#include "PerformancePanel.h"
#include "PreferencesPanel.h"
#include "ProjectSettingsPanel.h"
#include "Shortcuts.h"
#include "TimelinePanel.h"
#include "TransformGizmo.h"
#include "ValueEditor.h"
#include "ViewportView.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/core/AssetPath.h"
#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/editor/EditorApp.h"
#include "plana/editor/SceneHandoff.h"
#include "plana/platform/InputFrame.h"
#include "plana/platform/Process.h"
#include "plana/rhi/RhiTypes.h"
#include "plana/runtime/EntityBounds.h"
#include "plana/runtime/Runtime.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/Components.h"
#include "plana/world/DebugDrawBuffer.h"
#include "plana/world/World.h"

namespace plana::editor {

struct EditorSession::ImplState {
    explicit ImplState(EditorConfig InConfig)
        : Config(std::move(InConfig)) {}

    const EditorConfig Config;
    // As it was last written.
    EditorLayout Layout;
    f64 NextLayoutCheckInSec = 0.0;
    EditorContext Editor;
    bool Initialized = false;
    u64 InputCallbackId = 0;
    u64 BeforeRenderCallbackId = 0;
    u64 BetweenFramesCallbackId = 0;

    rhi::SamplerHandle UiLinearSampler{};

    // The color, curve or gradient that is open under the rows.
    ValueEditor OpenValue;
    // Its panel takes room from the rows, so its row is scrolled back into view once the panel is laid out.
    bool RevealOpenValue = false;
    std::optional<usize> OpenValueRow;
    // The last press of the pointer was on the keys of the open curve or gradient.
    bool PressedOnKeys = false;
    // Then the arrow keys walk through the Outliner's rows.
    bool PressedOnOutliner = false;
    void ShowNotice(const ValueNotice& Notice);
    bool PointerDown = false;
    bool PointerDragging = false;
    // What the dragged number was on each entity the drag edits.
    std::map<core::Uuid, core::Json> DragStarts;
    [[nodiscard]] std::optional<core::Json> ReadDrag(const FieldRowSource& Row, const ui::UiRequestedAction& Action);
    // Undo in the middle of a drag takes the drag back; the pointer then does nothing until it is released.
    bool PointerDragCancelled = false;
    // The gizmo over the selected entity, and what it moves in while snapping.
    TransformGizmo Gizmo;
    GizmoSettings Handles;
    std::optional<GizmoHandle> HoveredHandle;
    // Set while a drag that began on the 3D view moves the viewer camera.
    std::optional<core::WorldPosition64> OrbitPivot;
    bool PanningCamera = false;
    // The last press on the 3D view that took no handle; a drag from it draws a box and selects what is inside.
    struct ViewportPress {
        core::Vec2 Pointer{0.0f, 0.0f};
        std::chrono::steady_clock::time_point At;
        // Selected already, and kept by a drag with Ctrl or Shift.
        std::vector<world::EntityId> Kept;
        bool Held = false;
        bool Moved = false;
    };
    ViewportPress LastPress;
    void SelectInBox(const ViewportView& View);
    [[nodiscard]] world::EntityId ChooseAlongRay(std::span<const world::EntityId> Hits, bool SamePlace) const;
    void ViewAlongAxis(const core::Vec3& Direction);
    void ViewFromSelected();
    void MoveSelectedToView();
    // Each selected entity down to the surface under it, or up to the one it is sunk in.
    void SnapSelectedToFloor();
    bool SnapOn = false;
    GizmoSnap Snap{.MoveM = 0.1f, .Rotate = core::Degrees{15.0f}, .Scale = 0.1f};
    struct DraggedEntity {
        world::EntityId Entity{};
        GizmoPose World{};
        world::TransformComponent Local{};
        core::Mat3 ParentSpace{1.0f};
        // The fields the drag sent last, so holding still sends nothing.
        core::Json Sent;
    };
    struct GizmoDragStart {
        // The entity the gizmo stands on; the others move with it.
        world::EntityId Active{};
        GizmoMode Mode = GizmoMode::Move;
        GizmoPose World{};
        std::vector<DraggedEntity> Entities;
        // Alt was held: copies are made once the pointer moves, and it is they that move.
        bool DuplicatesFirst = false;
    };
    GizmoDragStart GizmoStart;
    // The selection, kept by uuid for when Play, Stop or a rewind loads the scene again.
    std::vector<core::Uuid> SelectedIds;
    u64 SelectedInGeneration = 0;
    u64 SelectedInOpening = 0;
    world::DebugDrawParams HiddenDebugDraw;
    bool CaptureAsked = false;
    u64 BuiltFrames = 0;
    u64 SavedOperationsCount = 0;
    // The frame's keys, taken before the ticks and run as shortcuts with the frame's UI (OnBeforeRender).
    platform::InputFrame FrameKeys;
    // The keys held when the left button went down: a click counts them, also when they are let go before it.
    platform::InputFrame PressKeys;
    std::array<ChordRepeat, EditorShortcuts.size()> ShortcutRepeats{};
    CrashRelaunch Relaunch;
    // This run was started after a crash and its first frame has not come yet.
    bool ReturnsFromCrash = false;
    bool HadWindowFocus = true;
    // The last frame that a person or an AI needed at full speed.
    std::chrono::steady_clock::time_point ActiveAt = std::chrono::steady_clock::now();
    u64 CommandsRunWhenActive = 0;
    f64 NextGitReadInSec = 0.0;
    bool ViewportFocused = false;
    bool PersonPlays = false;
    EditorPlayState ShownPlay = EditorPlayState::Editing;
    // Of the open window from its usual place, in the shell's units, and where the pointer holds it.
    core::Vec2 WindowOffset{0.0f, 0.0f};
    std::optional<core::Vec2> WindowGrab;
    bool Immersive = false;
    bool WindowFullScreenBeforeImmersive = false;
    // Where the 3D view was laid out in the shell; nothing while it is not shown.
    std::optional<ui::UiNodeRect> ViewportRect;

    std::string HandoffCandidateScene;
    std::string HandoffCandidateModule;
    // The prefab the Make Prefab Variant dialog is about.
    std::string VariantBase;
    // The Editor started for that scene, until it has opened it; then this one closes.
    std::optional<u32> Handoff;
    struct ShellMenu {
        // The list that shows its rows.
        core::StringId List;
        // Its name in the command search; none for a right click's menu, whose rows another menu has too.
        const char* Name = "";
        std::vector<EditorMenuItem> EditorShellResource::* Shown = nullptr;
        std::vector<ShellMenuRow> (ImplState::*ListRows)() = nullptr;
        std::vector<ShellMenuRow> Rows{};
    };
    // Each frame's rows answer the next frame's clicks.
    std::vector<ShellMenu> Menus = ListMenus();
    bool MenuOpen = false;
    u64 EditsInReflections = 0;
    // A menu was open when the frame's keys came, so they are not shortcuts.
    bool MenuTakesKeys = false;
    std::vector<ui::UiRequestedAction> PendingShellActions;
    using ActionHandler = std::function<void(const ui::UiRequestedAction&)>;
    // What answers each action of the shell's screens. A screen that names any other action does not load.
    std::unordered_map<core::StringId, ActionHandler, core::StringIdHasher> ActionHandlers;
    // What the unsaved changes dialog holds back until the person saves or gives them up, and what that would lose.
    std::function<void()> AfterUnsaved;
    agent::WorkLostBy UnsavedStep = agent::WorkLostBy::Quitting;
    OutlinerPanel Outliner{Editor};
    DetailsPanel Details{Editor};
    EnvironmentMixerPanel EnvironmentMixer{Editor};
    ProjectSettingsPanel ProjectSettings{Editor};
    OutputLogPanel OutputLog{Editor};
    PreferencesPanel PreferencesWindow{Editor};
    HelpPanel HelpWindow{Editor};
    DialogPanel Dialog{Editor};
    FileImports Imports{Editor, Dialog};
    EntityLinkPicker EntityLinks{Editor};
    std::unique_ptr<AiChatPanel> ChatPanel;
    // Of AiChatPanel::ListAgents, for the new chat the person is asked about; none keeps the one there is.
    std::optional<usize> NewChatAgent;
    std::unique_ptr<ContentBrowserPanel> ContentBrowser;
    PerformancePanel Performance{Editor};
    ChangesPanel UnsavedChanges{Editor};
    TimelinePanel Timeline;
    ParticlePanel Particles{Editor.Shell};
    OpenParticleEffect Effect;

    static constexpr std::array<f64, 8> PlaySpeedSteps = {0.1, 0.25, 0.5, 1.0, 1.5, 2.0, 3.0, 4.0};

    struct ShellPage {
        const char* Label;
        const char* Page;
    };
    static constexpr std::array<ShellPage, 9> ShellPages = {{
        {.Label = "editor.panel.outliner", .Page = "page_outliner"},
        {.Label = "editor.panel.details", .Page = "page_details"},
        {.Label = "editor.panel.env_mixer", .Page = "page_env_mixer"},
        {.Label = "editor.panel.ai_chat", .Page = "page_ai_chat"},
        {.Label = "editor.panel.content_browser", .Page = "page_content_browser"},
        {.Label = "editor.panel.output_log", .Page = "page_output_log"},
        {.Label = "editor.panel.changes", .Page = "page_changes"},
        {.Label = "editor.panel.timeline", .Page = "page_timeline"},
        {.Label = "editor.panel.profiler", .Page = "page_profiler"},
    }};

    // What the next start brings back (EditorSessionLayout.cpp).
    [[nodiscard]] std::filesystem::path GetLayoutFile() const;
    void RestoreLayout();
    void RememberLayout();
    // The scenes of this game opened before the one that is open.
    [[nodiscard]] std::vector<std::string> ListRecentScenes() const;

    // Frame hooks (EditorApp.cpp).
    void OnBeforeRender(const runtime::FrameContext& FrameContext);
    [[nodiscard]] AiChatContextInfo MakeChatContext() const;
    void OnInputStage(const runtime::FrameContext& Frame);

    // Where unsaved edits wait for a run after a crash; nothing while they are not kept.
    std::optional<std::filesystem::path> UnsavedEditsDirectory;
    void AutosaveUnsavedEdits(std::chrono::steady_clock::time_point Now);
    [[nodiscard]] std::string_view GetUnsavedEditsGame() const;

    // Scene files and reopening in another game (EditorSessionScenes.cpp).
    [[nodiscard]] std::string_view GetActiveGameName() const noexcept;
    [[nodiscard]] std::string ReadSceneRequiredModule(std::string_view ScenePath) const;
    [[nodiscard]] std::filesystem::path ResolveProjectRegistryPath() const;
    [[nodiscard]] core::Result<core::Json> ReadProjectRegistry() const;
    [[nodiscard]] std::vector<GameProjectScene> ListOtherProjectScenes() const;
    [[nodiscard]] core::Result<std::filesystem::path> FindHandoffExecutable(std::string_view GameModule) const;
    [[nodiscard]] core::Result<void> RequestSceneHandoff(std::string_view ScenePath);
    [[nodiscard]] core::Result<void> RequestSceneHandoff(std::string_view ScenePath, std::string_view Module);
    void UpdateHandoff();
    void ShowHandoffFailure(std::string Reason);
    // Opens a scene once unsaved changes are settled, or asks to reopen in the game it needs.
    void PickScene(const std::string& ScenePath);
    void AskToReopenInGame(const std::string& ScenePath, std::string Module);
    // Every scene of the Load Scene dialog: this game's, then the other games', then the engine's.
    [[nodiscard]] std::vector<DialogChoice> ListSceneChoices();
    [[nodiscard]] std::vector<std::string> ListLoadableScenes() const;
    [[nodiscard]] static bool IsLoadableScenePath(std::string_view Path);
    // Between frames: the chat swaps in the game code it built.
    void SwapGameCodeIfBuilt();
    [[nodiscard]] core::Result<void> LoadSceneAndResetSelection(std::string_view Path);
    // Pauses and clears the selection for the scene just opened from this file.
    void ShowOpenedScene(const std::string& Path);
    // Entity ids change when the world is made again; uuids stay.
    [[nodiscard]] std::vector<core::Uuid> ListSelectedIds();
    void SelectIds(std::span<const core::Uuid> Ids);
    // Play, Stop, a rewind or new game code loaded the open scene again since RememberSelection.
    [[nodiscard]] bool IsSelectionOfReloadedScene() const;
    void KeepSelectionOfReloadedScene();
    void RememberSelection();
    // Returns what the status bar says about the scene.
    [[nodiscard]] core::Result<std::string> SaveLoadedScene();
    // game://scenes/untitled.scene.json, or with the first free number.
    [[nodiscard]] bool HasOnlySettingsToSave() const;
    [[nodiscard]] std::string MakeNewScenePath() const;
    // Saves the scene to another file and goes on in that one.
    [[nodiscard]] core::Result<void> SaveSceneAs(const std::string& Path);
    [[nodiscard]] core::Result<void> OpenSavedEffect(const std::string& LeftPath, const std::string& Path);
    // The status bar says what was saved and what was not.
    void SaveAll();
    // Scene: what became of saving it.
    void SaveAllButTheScene(const core::Result<std::string>& Scene);

    // Play control and shortcut commands (EditorSessionCommands.cpp).
    void ShowFailure(const core::Result<void>& Done);
    void SetPaused(bool Paused);
    // Play has started, or a cutscene is shown while editing.
    [[nodiscard]] bool CanStop() const;
    // Asks first when the game is in another scene and that one has edits.
    void StopPlay();
    void ReturnToEditing();
    void ChangePlaySpeed(bool Faster);
    void PauseIfEditorStart();
    [[nodiscard]] EditorPlayState CurrentPlayState() const;
    // Draws less often behind another window while nothing goes on, so that a build there has the computer.
    void RestInBackground();
    void StepOneTick();
    void RewindTo(f64 TimeSec);
    void StepBackOneTick();
    // The Timeline page over the play a rewind goes back over; its requests rewind, pause or step.
    [[nodiscard]] TimelineView DescribeRewindTimeline() const;
    void RunTimelineRequest(const TimelineRequest& Request);
    // The Timeline page while editing: a cutscene of the scene, shown without playing the game
    // (EditorSessionSequence.cpp). The selected entity's, or else the first one; invalid for a scene without one.
    [[nodiscard]] world::EntityId FindTimelineSequence() const;
    [[nodiscard]] TimelineView DescribeSequenceTimeline(world::EntityId Player) const;
    void RunSequenceRequest(world::EntityId Player, const TimelineRequest& Request);
    [[nodiscard]] bool IsSequenceCameraUsed() const;
    // The mouse wheel over the Timeline page moves its window sideways.
    void ScrollTimeline(const platform::InputFrame& Input);
    void RunCommand(ShortcutCommand Command);
    // False for a menu row or a button that would do nothing now.
    [[nodiscard]] bool CanRunCommand(ShortcutCommand Command) const;
    [[nodiscard]] bool HasSelected() const;
    // The same, and says in the status bar to select an entity.
    [[nodiscard]] bool RequireSelected();
    [[nodiscard]] std::optional<runtime::EntityBounds> MeasureSelectedBounds() const;
    void FocusSelection();
    // Opens the prefab the selected entity is an instance of in its own Editor window.
    void OpenSelectedPrefab();
    struct SelectedEdits {
        std::vector<core::Json> Done;
        usize Refused = 0;
        std::string FirstReason;
    };
    // Runs the command for each topmost selected entity that MakeParams gives parameters for, as one undo step.
    SelectedEdits EditEachSelected(
        std::string_view CommandName,
        const std::function<std::optional<core::Json>(world::EntityId)>& MakeParams
    );
    // Says after the status text how many edits were refused, and why.
    void AddRefused(const SelectedEdits& Edits);
    void DuplicateSelected();
    void SelectNone();
    // The selected instance of a prefab, when it can become plain entities.
    [[nodiscard]] world::EntityId FindUnpackable() const;
    void UnpackSelected();
    // Runs a command that makes entities and selects what it made.
    void SelectNewEntities(
        std::string_view CommandName,
        const core::Json& Params,
        std::string_view OneMade,
        std::string_view SeveralMade
    );
    // To the system's clipboard, so that a prefab's window or another scene can paste it. False when nothing was.
    [[nodiscard]] bool CopySelected();
    void PasteCopied();
    void SetGizmoMode(GizmoMode Mode);
    // Changes what an open window may cover.
    [[nodiscard]] static bool ActsOnScene(ShortcutCommand Command);
    [[nodiscard]] static bool NeedsSelected(ShortcutCommand Command);
    [[nodiscard]] bool IsPointerOnWindow() const;
    void DeleteSelected();
    // A Content Browser file was picked last, so a key that edits the picked entity must not reach the entity.
    [[nodiscard]] bool IsForPickedFile(ShortcutCommand Command);
    // Runs edit_undo or edit_redo and says in the status bar what changed.
    void TakeBackEdit(std::string_view CommandName, std::string_view Label);
    void SetImmersive(bool On);

    // The Create menu (EditorSessionCreate.cpp).
    struct CreateKind;
    [[nodiscard]] static std::span<const CreateKind> ListCreateKinds();
    [[nodiscard]] std::vector<ShellMenuRow> ListCreateRows();
    [[nodiscard]] ShellMenuRow NewParticleEffectRow();
    // Puts it on what the middle of the 3D view shows, or for a camera where the view is from, and selects it.
    void CreateEntity(const CreateKind& Kind);
    // Where a new entity goes for a point of the 3D view, on the grid while snapping is on.
    [[nodiscard]] std::optional<core::WorldPosition64> FindPlace(f32 NdcX, f32 NdcY) const;

    // What answers each action (EditorSessionActions.cpp).
    void RegisterActions();
    void RegisterMenuActions();
    void RegisterOutlinerActions();
    void Handle(core::StringId Name, ActionHandler Run);
    void Handle(std::span<const core::StringId> Names, const ActionHandler& Run);

    // Shell menus (EditorSessionMenus.cpp).
    [[nodiscard]] ShellMenuRow CommandRow(const char* Label, ShortcutCommand Command, bool GroupStart = false);
    // Every menu of the shell: a new one is one line here.
    [[nodiscard]] static std::vector<ShellMenu> ListMenus();
    [[nodiscard]] std::vector<ShellMenuRow> ListFileRows();
    [[nodiscard]] std::vector<ShellMenuRow> ListEditRows();
    // What can be done with the selected entities: part of the Edit menu, and the Outliner's right click.
    [[nodiscard]] std::vector<ShellMenuRow> ListSelectedRows();
    [[nodiscard]] std::vector<ShellMenuRow> ListContentRows();
    [[nodiscard]] std::vector<ShellMenuRow> ListHelpRows();
    [[nodiscard]] std::vector<ShellMenuRow> ListVisualizationRows();
    [[nodiscard]] std::vector<ShellMenuRow> ListShowRows();
    // The name of what is being dragged, beside the pointer.
    void ShowDragged(EditorShellResource& State) const;
    [[nodiscard]] std::vector<ShellMenuRow> ListViewRows();
    [[nodiscard]] std::vector<ShellMenuRow> ListWindowRows();
    [[nodiscard]] std::vector<ShellMenuRow> ListPlayOptionsRows();
    [[nodiscard]] std::vector<ShellMenuRow> ListSnapRows();
    [[nodiscard]] std::vector<DialogChoice> ListAgentChoices();
    [[nodiscard]] std::vector<DialogChoice> ListChatModeChoices();
    // Asks first when it would end a conversation.
    void AskForNewChat(std::optional<usize> Agent);
    void UpdateMenus(EditorShellResource& State);
    // Every row of every menu, for the command search.
    [[nodiscard]] std::vector<DialogChoice> ListCommandChoices();
    void UpdateShellState(f64 FrameDeltaSec);
    void RunActions(const std::vector<ui::UiRequestedAction>& Actions);
    // Sends the value still being typed in a field, so that a save or a question about unsaved work counts it.
    void FinishTyping();

    // Editor Preferences, Project Settings or the engine help (EditorSessionCommands.cpp).
    void ShowWindow(EditorWindow Window);

    // The modal dialog (EditorSessionDialogs.cpp).
    void OpenDialog(EditorDialog Kind);
    // Opens a dialog about the active selected entity, or says to select one.
    void OpenForSelected(EditorDialog Kind);
    void MakePrefabOfTarget(const std::string& Path);
    [[nodiscard]] core::Uuid ReadSelectedId() const;
    // The file the text field means; nothing while it names none.
    [[nodiscard]] std::optional<std::string> CompleteDialogPath() const;
    // The failed step leaves its dialog open, with what was typed.
    void KeepDialog(EditorDialog Kind, std::string Error);
    void ShowPicker(EditorDialogResource& State, std::string Title, std::string_view Confirm);
    void ShowDialogError(EditorDialogResource& State) const;
    void ShowDialogPath(EditorDialogResource& State) const;
    [[nodiscard]] std::string DescribeDialogTarget() const;
    void ShowOnlyTarget(EditorDialogResource& State) const;
    // The prefab of the selected instance, else the prefab open by itself, else empty.
    [[nodiscard]] std::string FindVariantBase() const;
    void OpenVariantDialog();
    void MakePrefabVariant(const std::string& Path);
    // Runs Then now when Step loses nothing, or after the person chose to save or not to.
    void AskAboutUnsaved(agent::WorkLostBy Step, std::function<void()> Then);
    void AskToQuit();
    // Closing the Editor would end a reply the AI is still making.
    [[nodiscard]] bool StopsAiWork(agent::WorkLostBy Step) const;
    void ListUnsaved(EditorDialogResource& State) const;
    void RunAfterUnsaved();
    void GoOnIfAllSaved();
    [[nodiscard]] std::string_view GetNewFileMount() const;
    // After a crash: asks whether to restore the edits it left unsaved, or restores them when the Editor started
    // again by itself.
    void AskAboutLeftoverEdits();
    void ListLeftover(EditorDialogResource& State) const;
    void RecoverLeftoverEdits();
    void SaveUnsavedAndGoOn();
    void UpdateDialog();
    // A scene is picked, or the search field holds the name of a file that is not listed.
    [[nodiscard]] bool CanLoadScene() const;
    void ConfirmDialog();
    void RunDialogAction(const ui::UiRequestedAction& Action);
    // Opens the files the window was given or asks to import them, one after the other.
    void UpdateImports();
    [[nodiscard]] bool OpenDroppedFile(std::string File);
    // File > Import...: the OS dialog that picks files to import.
    void PickFilesToImport();

    // What a person does in the field rows of Details, Env. Mixer and Project Settings
    // (EditorSessionFields.cpp).
    void AttachEntities(std::string_view DraggedUuid, const core::Uuid& Parent);
    void RunFieldButton(const FieldRowSource& Row);
    // A row of the Inspector or Tuning list asked for its action: open or close a section, save a tuning, or edit a
    // field through the same command an agent uses.
    void RunFieldRowAction(const ui::UiRequestedAction& Action);
    // Writes what ReadEdit makes of the field's value in every entity Details edits at once.
    void EditField(
        const FieldRowSource& Row,
        bool ByDrag,
        const std::function<std::optional<core::Json>(const FieldRowSource&)>& ReadEdit
    );
    void RemoveComponent(const FieldRowSource& Row);
    // Makes Row's field show Shown.
    void WriteFieldValue(const FieldRowSource& Row, core::Json Shown);
    // Opens the list of entities for a link's row, or waits for a click on one in the 3D view.
    void PickEntityFor(const FieldRowSource& Row, bool InViewport);
    // The value open under the rows of the shown page: follows the pointer on it, and closes once its row is gone.
    void UpdateOpenValue();
    // A field or button of the open value asked for its action.
    void EditOpenValue(const ui::UiRequestedAction& Action);
    [[nodiscard]] const FieldRowSource* FindOpenValueRow() const;
    // The rows of the shown page beside the viewport, and the UI list that shows them.
    struct ShownFieldRows {
        std::string_view List;
        std::span<const FieldRowSource> Sources;
    };
    [[nodiscard]] ShownFieldRows GetShownFieldRows() const;
    // A drag of a slider or the gizmo is one undo step, and agents cannot edit the entities until the pointer lets go.
    void BeginPointerDrag(std::vector<std::string> Held);
    void EndPointerDrag();
    // False when the drag had changed nothing yet, so there is nothing to undo.
    [[nodiscard]] bool CancelPointerDrag();

    // The particle effect that is open by itself (EditorSessionParticles.cpp).
    // Reads the open effect for this frame.
    void ReadOpenEffect();
    // The effect's values as Details shows them.
    void UpdateEffectRows();
    void PatchEffect(core::Json Patch);
    void DeleteEmitter();
    [[nodiscard]] core::Result<void> RenameEmitter(const std::string& NewName);
    void MakeParticleEffect(const std::string& Path);
    void RunEffectButton(const FieldRowSource& Row);
    // What can be added to the selected emitter and the effect, for the Add dialog.
    [[nodiscard]] std::vector<DialogChoice> ListEffectAdditions();
    [[nodiscard]] std::vector<std::string> ListShownEmitters() const;
    void ShowOnlyEmitters(const std::vector<std::string>& Names);
    // The eye of an emitter's row.
    void ToggleEmitter(const std::string& Name);
    // A new emitter or a copy of the one named, selected so that Details shows it.
    void AddEmitter(std::string_view CopyOf = {});
    void RecordEffect();

    // Pictures and videos of what the 3D Viewport shows (EditorSessionCapture.cpp).
    void CaptureIfAsked();
    [[nodiscard]] bool IsRecording();
    void ToggleRecording();
    // Through the recorder behind render_record.
    void StartRecording(agent::SceneRecording Wanted);
    void UpdateRecording();

    // The 3D view (EditorSessionViewport.cpp).
    // Spawns the prefab or the effect dropped on the 3D view where the pointer let go of it.
    void DropFileOnViewport(const std::string& Path);
    void PlaceFile(const std::string& Path, const std::optional<core::WorldPosition64>& Place);
    // Sizes the 3D view to the shell's viewport node as just laid out (the whole window while immersive) and hands the
    // shell its texture.
    void PlaceViewport();
    // The hint and frame over the 3D view: who has the input, and the play state.
    void UpdateViewportHint();
    void UpdateGitStatus(EditorShellResource& State, f64 FrameDeltaSec);
    // True when the pointer is on the 3D view and no shell menu covers it.
    [[nodiscard]] bool IsPointerOnViewport() const;
    void MoveOpenWindow();
    void UpdateViewportFocus(const platform::InputFrame& Input);
    // Keys type into a text field, so they are not shortcuts or game input.
    [[nodiscard]] bool IsTyping() const noexcept;
    [[nodiscard]] bool GameHasInput() const;
    // The view is the Editor's own camera: while editing, and always over an open effect, which has no game to look
    // through.
    [[nodiscard]] bool IsViewerCameraUsed() const;

    // Selecting and moving entities in the 3D view (EditorSessionGizmo.cpp).
    // A press of the left button drags the gizmo's handle under the pointer, or selects the entity there.
    void UpdateViewportCamera(const platform::InputFrame& Input);
    [[nodiscard]] std::optional<core::WorldPosition64> FindOrbitPivot() const;
    void UpdateViewportPointer(const platform::InputFrame& Input);
    [[nodiscard]] std::optional<ViewportView> FindViewportView() const;
    // The selected entities; none through a cutscene's camera, which shows the picture alone.
    [[nodiscard]] std::span<const world::EntityId> ListMarkedEntities() const;
    // Nothing while the gizmo is not shown.
    [[nodiscard]] std::optional<GizmoPose> FindGizmoPose() const;
    [[nodiscard]] std::vector<DraggedEntity> ListDraggedEntities() const;
    void BeginGizmoDrag(const ViewportView& View, const GizmoPose& Pose, GizmoHandle Handle, core::Vec2 Pointer);
    void EndGizmoDrag();
    void DragSelectedTo(const GizmoPose& Pose);
    void DrawGizmo(core::UiDrawList& Out) const;
    void UpdateGizmoTools(EditorShellResource& State) const;
};

}  // namespace plana::editor
