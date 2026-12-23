#pragma once

// Private state of plana::editor::EditorSession (PIMPL), shared by the files that implement it, one per job:
// EditorApp.cpp (the public API and the frame hooks), EditorSessionScenes.cpp (scene files and reopening in
// another game), EditorSessionCommands.cpp (play control and shortcut commands), EditorSessionMenus.cpp (the
// shell's menus and buttons), EditorSessionDialogs.cpp, EditorSessionPreferences.cpp (Editor Preferences and the
// engine help), EditorSessionPanels.cpp (Outliner, Details, World
// Settings and Output Log rows), EditorSessionViewport.cpp (the 3D view) and EditorSessionGizmo.cpp (selecting and
// moving entities in it), EditorSessionParticles.cpp (an open particle effect and recording). Only the Editor's own
// sources include this.

#include <array>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include "AiChatPanel.h"
#include "ChangesPanel.h"
#include "ContentBrowser.h"
#include "CrashRelaunch.h"
#include "EditorPreferences.h"
#include "EditorShell.h"
#include "EntitySelection.h"
#include "FieldRows.h"
#include "HelpTopics.h"
#include "ParticlePanel.h"
#include "PerformancePanel.h"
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
#include "plana/runtime/Runtime.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/Components.h"
#include "plana/world/DebugDrawBuffer.h"
#include "plana/world/World.h"

namespace plana::editor {

struct EditorSession::ImplState {
    // The commands agents also run, and their Runtime; set while the session is initialized.
    agent::EditorCommandRegistry* Commands = nullptr;
    runtime::Runtime* RuntimePtr = nullptr;
    EditorConfig Config{};
    bool Initialized = false;
    u64 InputCallbackId = 0;
    u64 BeforeRenderCallbackId = 0;
    u64 BetweenFramesCallbackId = 0;

    rhi::SamplerHandle UiLinearSampler{};

    EntitySelection Selection;
    bool InitialSelectionDone = false;
    // What the Outliner's and Details' search fields hold; empty shows everything.
    std::string OutlinerSearch;
    std::string DetailsSearch;
    // The entities whose children the Outliner lists, by uuid so they stay open when Stop or a load replaces the
    // entities. A search lists them all.
    std::set<core::Uuid> OpenEntities;
    // The active entity Outliner and Details last scrolled to.
    world::EntityId RevealedEntity{};
    // Output Log: lines after this log sequence are shown (Clear moves it), and the last sequence shown.
    u64 OutputLogClearedAfter = 0;
    std::optional<u64> OutputLogShownSequence;
    FieldRows InspectorRows;
    FieldRows WorldSettingsRows;
    // Kept until a tuning changes.
    FieldRows ProjectSettingsRows;
    // The input binding row (FieldRowSource::Path) that takes the next key pressed.
    std::optional<std::vector<std::string>> AddingKeyTo;
    // Slots are append-only within a World. A closed section shows no fields and needs no revision.
    std::vector<std::optional<u64>> ShownTuningRevisions;
    // Which sections of Details and World Settings, and of Project Settings, a person opened or closed.
    FieldSections Sections;
    FieldSections ProjectSections;
    // Project Settings: the picked category, its search text, and whether the search covers every category, as it does
    // until a category is picked.
    std::string ProjectCategory = "Rendering";
    std::string ProjectSearch;
    bool SearchesEveryCategory = true;
    // The color, curve or gradient that is open under the rows.
    ValueEditor OpenValue;
    // Its panel takes room from the rows, so its row is scrolled back into view once the panel is laid out.
    bool RevealOpenValue = false;
    bool PointerDown = false;
    bool PointerDragging = false;
    // The gizmo over the selected entity, and what it moves in while snapping.
    TransformGizmo Gizmo;
    GizmoSettings Handles;
    std::optional<GizmoHandle> HoveredHandle;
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
    };
    GizmoDragStart GizmoStart;
    bool WasRunning = true;
    world::DebugDrawParams HiddenDebugDraw;
    std::string StatusBanner;
    u64 BuiltFrames = 0;
    u64 SavedOperationsCount = 0;
    // The frame's keys, taken before the ticks and run as shortcuts with the frame's UI (OnBeforeRender).
    platform::InputFrame FrameKeys;
    std::array<ChordRepeat, EditorShortcuts.size()> ShortcutRepeats{};
    // The window open over the panels.
    enum class EditorWindow : u8 { None, Preferences, ProjectSettings, Help };
    EditorWindow OpenWindow = EditorWindow::None;
    // Editor Preferences: the person's settings and the file that keeps them (none = not saved), what the search field
    // holds, the EditorShortcuts row of each shown line (nothing for a heading), the row waiting for its new key and
    // the line under the list.
    EditorPreferences Preferences;
    std::filesystem::path PreferencesFile;
    CrashRelaunch Relaunch;
    // This run was started after a crash and its first frame has not come yet.
    bool ReturnsFromCrash = false;
    std::string PreferencesSearch;
    std::vector<std::optional<usize>> ShownKeyRows;
    std::optional<usize> CapturingKey;
    std::string PreferencesNote;
    bool HadWindowFocus = true;
    std::vector<HelpTopic> HelpTopics;
    usize HelpShownTopic = 0;
    bool ViewportFocused = false;
    bool Immersive = false;
    bool WindowFullScreenBeforeImmersive = false;
    // Where the 3D view was laid out in the shell; nothing while it is not shown.
    std::optional<ui::UiNodeRect> ViewportRect;

    std::unordered_set<std::string> DirtyTuningDomains;
    std::vector<std::string> LoadableScenes;
    std::vector<GameProjectScene> OtherProjectScenes;
    std::string HandoffCandidateScene;
    std::string HandoffCandidateModule;
    std::optional<platform::ProcessLaunchRequest> PendingHandoff;
    EditorShell Shell;
    // The shell's menus; each frame's rows answer the next frame's clicks.
    enum class ShellMenu : u8 {
        File,
        LoadScene,
        Edit,
        Create,
        View,
        Visualization,
        Show,
        Window,
        Help,
        PlayOptions,
        Snap,
        Count
    };
    std::array<std::vector<ShellMenuRow>, static_cast<usize>(ShellMenu::Count)> ShellMenus;
    bool MenuOpen = false;
    std::vector<ui::UiRequestedAction> PendingShellActions;
    // The modal dialog shown over the Editor (shell "dialog"), and the text of its field.
    enum class EditorDialog : u8 {
        None,
        Handoff,
        LoadPath,
        SavePath,
        Rename,
        Import,
        MakePrefab,
        Recover,
        AddComponent,
        SearchCommands,
        Unsaved
    };
    EditorDialog Dialog = EditorDialog::None;
    std::string DialogText;
    // A row of a search dialog: its text, the text beside it and what choosing it does.
    struct DialogChoice {
        std::string Label;
        std::string Detail;
        std::function<void()> Run;
    };
    // Every row, the rows (indices) that match DialogText, and which of those Enter chooses.
    std::vector<DialogChoice> DialogChoices;
    std::vector<usize> DialogMatches;
    usize DialogPicked = 0;
    // Files dropped on the window or picked with File > Import..., imported one dialog at a time (front first).
    std::deque<std::string> ImportQueue;
    // The Import dialog was confirmed: it shows "Importing" for a frame, then asset_import runs (OnBeforeRender).
    bool ImportConfirmed = false;
    // Why the confirmed import or prefab failed; the dialog stays open to fix the path or cancel.
    std::string DialogError;
    // What the unsaved changes dialog holds back until the person saves or gives them up.
    std::function<void()> AfterUnsaved;
    std::unique_ptr<AiChatPanel> ChatPanel;
    std::unique_ptr<ContentBrowserPanel> ContentBrowser;
    PerformancePanel Performance;
    ChangesPanel UnsavedChanges;
    TimelinePanel Timeline;
    // Off: look around freely while a cutscene is shown.
    bool FollowSequenceCamera = true;
    ParticlePanel Particles;
    // The particle effect open by itself, as particle_inspect shows it; the path is empty while something else is open.
    std::string EffectPath;
    core::Json Effect;
    bool EffectUnsaved = false;
    std::vector<std::string> HiddenEmitters;
    // Details shows only this emitter; empty shows all.
    std::string SelectedEmitter;

    static constexpr std::array<f64, 8> PlaySpeedSteps = {0.1, 0.25, 0.5, 1.0, 1.5, 2.0, 3.0, 4.0};

    struct ShellPage {
        const char* Label;
        const char* Page;
    };
    static constexpr std::array<ShellPage, 9> ShellPages = {{
        {.Label = "editor.panel.outliner", .Page = "page_outliner"},
        {.Label = "editor.panel.details", .Page = "page_details"},
        {.Label = "editor.panel.world_settings", .Page = "page_world_settings"},
        {.Label = "editor.panel.ai_chat", .Page = "page_ai_chat"},
        {.Label = "editor.panel.content_browser", .Page = "page_content_browser"},
        {.Label = "editor.panel.output_log", .Page = "page_output_log"},
        {.Label = "editor.panel.changes", .Page = "page_changes"},
        {.Label = "editor.panel.timeline", .Page = "page_timeline"},
        {.Label = "editor.panel.profiler", .Page = "page_profiler"},
    }};

    // Frame hooks (EditorApp.cpp).
    void OnBeforeRender(const runtime::FrameContext& FrameContext);
    [[nodiscard]] AiChatContextInfo MakeChatContext() const;
    void OnInputStage(const runtime::FrameContext& Frame);

    // Scene files and reopening in another game (EditorSessionScenes.cpp).
    [[nodiscard]] std::string_view GetActiveGameName() const noexcept;
    [[nodiscard]] std::string ReadSceneRequiredModule(std::string_view ScenePath) const;
    [[nodiscard]] std::filesystem::path ResolveProjectRegistryPath() const;
    [[nodiscard]] core::Result<core::Json> ReadProjectRegistry() const;
    [[nodiscard]] std::vector<GameProjectScene> ListOtherProjectScenes() const;
    [[nodiscard]] core::Result<std::filesystem::path> FindHandoffExecutable(std::string_view GameModule) const;
    [[nodiscard]] core::Result<void> RequestSceneHandoff(std::string_view ScenePath);
    [[nodiscard]] core::Result<void> RequestSceneHandoff(std::string_view ScenePath, std::string_view Module);
    void PickSceneFromMenu(const std::string& ScenePath);
    [[nodiscard]] std::vector<std::string> ListLoadableScenes() const;
    // Between frames: the chat swaps in the game code it built.
    void SwapGameCodeIfBuilt();
    [[nodiscard]] core::Result<void> LoadSceneAndResetSelection(std::string_view Path);
    // Pauses and clears the selection for the scene just opened from this file.
    void ShowOpenedScene(const std::string& Path);
    // Entity ids change when the world is made again; uuids stay.
    [[nodiscard]] std::vector<core::Uuid> ListSelectedIds();
    void SelectIds(std::span<const core::Uuid> Ids);
    // Returns what the status bar says about the scene.
    [[nodiscard]] core::Result<std::string> SaveLoadedScene();
    // Saves the scene to another file and goes on in that one.
    [[nodiscard]] core::Result<void> SaveSceneAs(const std::string& Path);
    // The status bar says what was saved and what was not.
    void SaveSceneAndModifiedTuning();
    void SaveEffectsAndTuning(std::string_view SceneText);

    // Play control and shortcut commands (EditorSessionCommands.cpp).
    // Runs a command of the registry as the person, the same one agents call; the status bar says why it failed.
    [[nodiscard]] core::Result<core::Json> InvokeAsPerson(
        std::string_view CommandName,
        const core::Json& Params = core::Json::MakeObject()
    );
    // The same for a caller that needs no answer.
    void RunAsPerson(std::string_view CommandName, const core::Json& Params);
    void ShowFailure(const core::Result<void>& Done);
    void SetPaused(bool Paused);
    void StopPlay();
    void ChangePlaySpeed(bool Faster);
    void PauseIfEditorStart();
    [[nodiscard]] EditorPlayState CurrentPlayState() const;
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
    void FocusSelection();
    // Opens the prefab the selected entity is an instance of in its own Editor window.
    void OpenSelectedPrefab();
    // Runs a command for each topmost selected entity as one undo step, and gives what each that worked returned.
    [[nodiscard]] std::vector<core::Json> EditEachSelected(std::string_view CommandName);
    void DuplicateSelected();
    void DeleteSelected();
    // Create menu: spawns an entity with these components where the middle of the 3D view hits the scene, and
    // selects it.
    void CreateEntity(std::string_view Name, core::Json Components);
    // Runs edit_undo or edit_redo and says in the status bar what changed.
    void TakeBackEdit(std::string_view CommandName, std::string_view Label);
    void SetImmersive(bool On);

    // Shell menus and buttons (EditorSessionMenus.cpp).
    [[nodiscard]] ShellMenuRow CommandRow(const char* Label, ShortcutCommand Command, bool GroupStart = false);
    [[nodiscard]] std::vector<ShellMenuRow> ListFileRows();
    [[nodiscard]] std::vector<ShellMenuRow> ListLoadSceneRows();
    [[nodiscard]] std::vector<ShellMenuRow> ListEditRows();
    [[nodiscard]] std::vector<ShellMenuRow> ListCreateRows();
    [[nodiscard]] std::vector<ShellMenuRow> ListViewRows();
    [[nodiscard]] std::vector<ShellMenuRow> ListWindowRows();
    [[nodiscard]] std::vector<ShellMenuRow> ListPlayOptionsRows();
    [[nodiscard]] std::vector<ShellMenuRow> ListSnapRows();
    void ReadLoadableScenes();
    void UpdateMenus(EditorShellResource& State);
    // Every row of every menu, for the command search.
    [[nodiscard]] std::vector<DialogChoice> ListCommandChoices();
    void UpdateShellState(f64 FrameDeltaSec);
    void RunShellAction(const ui::UiRequestedAction& Action);

    // Editor Preferences and the engine help (EditorSessionPreferences.cpp).
    void ShowWindow(EditorWindow Window);
    // Reads the preferences file: at the start, and when a person comes back to this window, because another Editor
    // may have changed it.
    void ReadPreferences();
    void SavePreferences();
    // The key pressed while a row of the key list waits for one; true while a row waits, so keys are not shortcuts.
    [[nodiscard]] bool TakeCapturedKey(const platform::InputFrame& Keys);
    void ChangeKey(usize Row, KeyChord Chord);
    void UpdatePreferencesWindow();
    void RunPreferencesAction(const ui::UiRequestedAction& Action);
    void UpdateHelpWindow();
    void RunHelpAction(const ui::UiRequestedAction& Action);

    // The modal dialog (EditorSessionDialogs.cpp).
    void OpenDialog(EditorDialog Kind);
    // Opens a dialog about the active selected entity, or says to select one.
    void OpenForSelected(EditorDialog Kind);
    // Shows the rows of a search dialog that match its field.
    void UpdateDialogChoices(EditorShellResource& State);
    // Up and Down in a search dialog.
    void MoveDialogPick(const platform::InputFrame& Input);
    void RunDialogChoice(usize Match);
    void MakePrefabOfSelected();
    // Runs Then now when nothing is unsaved, or after the person chose to save or not to. LeavesEditor also counts
    // tuning, which opening another scene keeps.
    void AskAboutUnsaved(bool LeavesEditor, std::function<void()> Then);
    void ListUnsaved(EditorShellResource& State) const;
    void RunAfterUnsaved();
    void GoOnIfAllSaved();
    [[nodiscard]] std::string_view GetNewFileMount() const;
    // After a crash: asks whether to restore the edits it left unsaved, or restores them when the Editor started
    // again by itself.
    void AskAboutLeftoverEdits();
    void ListLeftover(EditorShellResource& State) const;
    void RecoverLeftoverEdits();
    void SaveUnsavedAndGoOn();
    void UpdateDialog();
    void ConfirmDialog();
    void RunDialogAction(const ui::UiRequestedAction& Action);
    // Queues the files the window was given and opens the Import dialog for the first; runs a confirmed import.
    void UpdateImports();
    // File > Import...: the OS dialog that picks files to import.
    void PickFilesToImport();

    // Outliner, Details, World Settings, Project Settings and Output Log rows (EditorSessionPanels.cpp).
    // Sends the fields the person changed in a component's rows through entity_patch, the edit command agents use, so
    // the edit is checked, saved and followed by physics the same way (AGENTS.md rule `shared-editor-commands`).
    void EditComponent(const core::Uuid& Entity, const std::string& ComponentName, core::Json Changed);
    void UpdateHierarchyRows();
    // On a newly selected entity: opens the entities above it, scrolls the Outliner to its row and Details to the top.
    void OpenAncestorsOfNewSelection();
    void ScrollToNewSelection();
    void ToggleChildren(const ui::UiRequestedAction& Action);
    void SelectOutlinerRow(usize Row, world::EntityId Picked);
    void UpdateInspectorRows();
    // The components the active selected entity does not have, for the Add Component dialog.
    [[nodiscard]] std::vector<DialogChoice> ListAddableComponents();
    // Marks the rows (from First on) of fields whose change is not saved yet, and says who made it.
    void MarkUnsavedFields(FieldRows& Rows, usize First) const;
    void AddMaterialRows();
    void RunFieldButton(const FieldRowSource& Row);
    // World Settings: what the open scene saves, the Scene Look sections.
    void UpdateWorldSettingsRows();
    // Project Settings: what every scene of the game shares, the tunings by category.
    void UpdateProjectSettingsWindow();
    void RunProjectSettingsAction(const ui::UiRequestedAction& Action);
    void EditTuning(const std::string& Name, const std::vector<std::string>& Path, core::Json Value);
    // Gives the waiting input binding row the key pressed this frame; true while the keys are its own.
    [[nodiscard]] bool TakeAddedKey(const platform::InputFrame& Keys);
    // One section per look component of the scene: its environment, its sun and its active camera.
    void AddSceneLookRows();
    void SaveTuning(std::string_view Name);
    // A row of the Inspector or Tuning list asked for its action: open or close a section, save a tuning, or edit a
    // field through the same command an agent uses.
    void RunFieldRowAction(const ui::UiRequestedAction& Action);
    // Makes Row's field show Shown.
    void WriteFieldValue(const FieldRowSource& Row, core::Json Shown);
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
    void BeginPointerDrag(std::vector<core::Uuid> Held);
    void EndPointerDrag();
    // The newest log lines while the Output Log page is shown.
    void UpdateOutputLogRows();
    // The Outliner's and Details' search fields and the Output Log's Clear button; false for other actions.
    [[nodiscard]] bool RunPanelAction(const ui::UiRequestedAction& Action);
    // The eye of an Outliner row: hides the row's entity or shows it again, through entity_patch.
    void ToggleVisibility(const ui::UiRequestedAction& Action);

    // The particle effect that is open by itself (EditorSessionParticles.cpp).
    // Reads the open effect for this frame; false while something else is open.
    [[nodiscard]] bool ReadOpenEffect();
    // The Outliner lists its emitters and Details their modules and values.
    void UpdateEmitterRows();
    void UpdateEffectRows();
    void PatchEffect(core::Json Patch);
    void RunEffectButton(const FieldRowSource& Row);
    // What can be added to the selected emitter and the effect, for the Add dialog.
    [[nodiscard]] std::vector<DialogChoice> ListEffectAdditions();
    [[nodiscard]] std::vector<std::string> ListShownEmitters() const;
    void ShowOnlyEmitters(const std::vector<std::string>& Names);
    // The eye of an emitter's row.
    void ToggleEmitter(const std::string& Name);
    // Records what the viewport shows, in a scene too, through the recorder behind render_record.
    void RecordViewport();
    void UpdateRecording();

    // The 3D view (EditorSessionViewport.cpp).
    // Spawns the prefab or the effect dropped on the 3D view where the pointer let go of it.
    void DropFileOnViewport(const std::string& Path);
    // Sizes the 3D view to the shell's viewport node as just laid out (the whole window while immersive) and hands the
    // shell its texture.
    void PlaceViewport();
    // The hint and frame over the 3D view: who has the input, and the play state.
    void UpdateViewportHint();
    // True when the pointer is on the 3D view and no shell menu covers it.
    [[nodiscard]] bool IsPointerOnViewport() const;
    void UpdateViewportFocus(const platform::InputFrame& Input);
    // Keys type into a text field, so they are not shortcuts or game input.
    [[nodiscard]] bool IsTyping() const noexcept;
    [[nodiscard]] bool GameHasInput() const;
    // The view is the Editor's own camera: while editing, and always over an open effect, which has no game to look
    // through.
    [[nodiscard]] bool IsViewerCameraUsed() const;

    // Selecting and moving entities in the 3D view (EditorSessionGizmo.cpp).
    // A press of the left button drags the gizmo's handle under the pointer, or selects the entity there.
    void UpdateViewportPointer(const platform::InputFrame& Input);
    [[nodiscard]] std::optional<ViewportView> FindViewportView() const;
    // The selected entities; none through a cutscene's camera, which shows the picture alone.
    [[nodiscard]] std::span<const world::EntityId> ListMarkedEntities() const;
    // Nothing while the gizmo is not shown.
    [[nodiscard]] std::optional<GizmoPose> FindGizmoPose() const;
    void BeginGizmoDrag(const ViewportView& View, const GizmoPose& Pose, GizmoHandle Handle, core::Vec2 Pointer);
    void EndGizmoDrag();
    void DragSelectedTo(const GizmoPose& Pose);
    void DrawGizmo(core::UiDrawList& Out) const;
    void UpdateGizmoTools(EditorShellResource& State) const;
};

}  // namespace plana::editor
