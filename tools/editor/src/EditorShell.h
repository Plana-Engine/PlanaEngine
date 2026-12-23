#pragma once

// The Editor's frame drawn with plana::ui: the menu bar, the Main Toolbar (save, undo, play controls), the fixed panel
// regions (tab rows and splitters) and the status bar from engine://editor/ui/shell.ui.json. The 3D view fills the
// center over the bottom panel (AI Chat, Content Browser, Output Log, Changes, Timeline, Profiler), which
// can be hidden (the status bar then shows the buttons that bring it back); the right column stacks Outliner and
// Details / World Settings / Project Settings. It has its own UiWorld, which reads EditorShellResource from a small
// world of its own (UiBind), and draws on the Tools layer. Every panel is one of its pages; the 3D view is a
// TextureNode, and the dialogs, Editor Preferences and the engine help lie over the regions.

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "FieldRows.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/core/UiDrawList.h"
#include "plana/platform/InputFrame.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/EntityRef.h"

namespace plana::runtime {
class Runtime;
}

namespace plana::editor {

// One row of a shell menu: Label is a string-table key, Text its {text} argument (a scene path, a mode name), Keys
// the shortcut shown on the right. GroupStart draws a line above the row.
struct EditorMenuItem {
    std::string Label;
    std::string Text;
    std::string Keys;
    bool Checked = false;
    bool GroupStart = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// One row of the Outliner: the entity's name, set in by Indent ("14px") under its parent, the arrow that shows or hides
// the entities under it, and string keys of the icon for its kind and of its eye (shown or hidden).
struct EditorEntityItem {
    // The click target and the label travel together when rows move.
    world::EntityRef Target;
    std::string Name;
    std::string Text;
    std::string Style = "row";
    std::string Indent = "0px";
    bool HasChildren = false;
    std::string Arrow = "editor.icon.closed";
    std::string KindIcon = "editor.icon.entity";
    std::string VisibilityIcon = "editor.icon.eye";

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// One row of a report page (Profiler, Output Log, help). Template names its row file, empty for a line of text; a
// meter row fills Fill (a length such as "40%") of its track, a columns row shows Label, Value, Third and Fourth.
struct EditorReportItem {
    std::string Template;
    std::string Label;
    std::string Value;
    std::string Third;
    std::string Fourth;
    std::string Fill = "0%";
    std::string Style = "editor_body";

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// One line of the key list in Editor Preferences: a shortcut with its key button, or a group heading (Template).
struct EditorKeyItem {
    std::string Template;
    std::string Action;
    std::string Keys;
    std::string KeysStyle = "editor_body";
    // It has another key than it starts with, so its Reset button shows.
    bool Changed = false;
    // Its key can be removed.
    bool CanClear = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// One bar of the Profiler frame graph: its height in the graph ("40%") and its panel style.
struct EditorBarItem {
    std::string Height = "0%";
    std::string Style = "editor_bar_fill";

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// One Content Browser tile: the prefab's path (dragged, shown as tooltip), its name, the texture name of its
// thumbnail once rendered (UiWorld::SetTexture) and the mark shown until then ("?", "...").
struct EditorContentItem {
    std::string Path;
    std::string Label;
    std::string Texture;
    std::string Mark;
    // String key of what the file is and the panel style of its color strip.
    std::string Kind = "editor.asset.prefab";
    std::string KindStyle = "editor_asset_prefab";

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// One AI Chat row. Template names its row file: empty for a line of text, or a message (Title the speaker), a tool call
// or error with details or a finished reply's steps (detail, detail_open: Title shown, Text once opened) or a
// permission question (Title the question, up to four answer buttons). Style is the text style of the line or Title.
struct EditorChatItem {
    std::string Template;
    std::string Title;
    std::string Text;
    std::string Style = "editor_body";
    std::string Choice0;
    std::string Choice1;
    std::string Choice2;
    std::string Choice3;
    bool ShowChoice0 = false;
    bool ShowChoice1 = false;
    bool ShowChoice2 = false;
    bool ShowChoice3 = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// One row of the Timeline page: a track (Label its name), a mark of the ruler, or a block on the tracks. Left, Top and
// Width place a block over the tracks ("40%", "26px"); Template names its row file: empty for a stretch of time, or a
// moment.
struct EditorTimelineItem {
    std::string Template;
    std::string Left = "0%";
    std::string Top = "0px";
    std::string Width = "0%";
    std::string Label;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// A menu row and what choosing it does.
struct ShellMenuRow {
    EditorMenuItem Item;
    std::function<void()> Run;
};

// What the shell screen shows; EditorSession rewrites it every frame.
struct EditorShellResource {
    static constexpr std::string_view ResourceName = "EditorShell";

    // The menu bar's menus (File, Edit, Create, View, Window, Help), their submenus and the Main Toolbar's play
    // options.
    std::vector<EditorMenuItem> FileMenu;
    std::vector<EditorMenuItem> LoadSceneMenu;
    std::vector<EditorMenuItem> EditMenu;
    std::vector<EditorMenuItem> CreateMenu;
    std::vector<EditorMenuItem> ViewMenu;
    std::vector<EditorMenuItem> VisualizationMenu;
    std::vector<EditorMenuItem> ShowMenu;
    std::vector<EditorMenuItem> WindowMenu;
    std::vector<EditorMenuItem> HelpMenu;
    std::vector<EditorMenuItem> PlayOptionsMenu;
    std::vector<EditorMenuItem> SnapMenu;
    // Main Toolbar: the shortcut labels in its tooltips, and Undo / Redo greyed out when there is nothing to take back.
    std::string SaveKeys;
    std::string UndoKeys;
    std::string RedoKeys;
    bool UndoDisabled = true;
    // Nothing plays, so there is nothing to stop.
    bool StopDisabled = true;
    bool RedoDisabled = true;
    // The capture button's shortcut, and the record button, which stops a running recording.
    std::string CaptureKeys;
    std::string RecordKeys;
    std::string RecordIcon = "editor.icon.record";
    std::string RecordIconStyle = "editor_icon";
    std::string RecordTip = "editor.tip.record";
    // The gizmo's buttons: which mode is on, the axes its handles follow, and snapping.
    bool GizmoMoveOn = true;
    bool GizmoRotateOn = false;
    bool GizmoScaleOn = false;
    std::string GizmoMoveKeys;
    std::string GizmoRotateKeys;
    std::string GizmoScaleKeys;
    std::string GizmoAxesIcon = "editor.icon.axes_world";
    std::string GizmoAxesTip = "editor.tip.axes_world";
    bool SnapOn = false;
    std::string PlayIcon = "editor.icon.play";
    std::string PlayTip = "editor.tip.play";
    std::string PlayKeys;
    std::string StopKeys;
    std::string StepKeys;
    // Timeline page: the playhead's place on the ruler (0 to 1, and as a length for the line over the tracks), the
    // time shown, the string key of the line beside it, the ruler's marks, the tracks and the blocks on them (one list,
    // each block placed on its track's row).
    f32 TimelineFraction = 0.0f;
    std::string TimelinePlayhead = "0%";
    std::string TimelineText;
    std::string TimelineNote = "editor.timeline.empty";
    std::string TimelinePlayIcon = "editor.icon.play";
    std::vector<EditorTimelineItem> TimelineMarks;
    std::vector<EditorTimelineItem> TimelineTracks;
    std::vector<EditorTimelineItem> TimelineItems;
    // The sideways scroll bar under the tracks, shown when the timeline is longer than one width: where the shown
    // window starts, 0 to 1.
    bool TimelineScrollShown = false;
    f32 TimelineScroll = 0.0f;
    std::string StepBackKeys;
    std::string PlayState = "editor.state.editing";
    std::string PlayStateStyle = "editor_muted";
    // Status line: the last Editor message, the tick, and the visualization mode and play speed when not the default.
    std::string Status;
    std::vector<EditorEntityItem> Entities;
    // The line over the Outliner's rows: the scene and how many entities it lists.
    std::string OutlinerCount;
    std::string InspectorTitle;
    std::string InspectorNote;
    bool InspectorCanAdd = false;
    bool InspectorCanOpenPrefab = false;
    std::vector<EditorFieldItem> InspectorRows;
    std::vector<EditorFieldItem> WorldSettingsRows;
    // The value editor under the rows (ValueEditor): the field, which of its parts show, and their texts. ValueTop is
    // the number at the top of the graph.
    bool ValueShown = false;
    std::string ValueTitle;
    bool ValueHasKeys = false;
    bool ValueHasColor = false;
    bool ValueHasNumber = false;
    bool ValueHasAlpha = false;
    bool ValueCanRemoveKey = false;
    std::string ValueKeysHeight = "120px";
    std::string ValueTop;
    std::string ValueLife;
    std::string ValueNumber;
    std::string ValueHex;
    std::string ValueBrightness;
    std::vector<EditorBarItem> FrameBars;
    std::vector<EditorReportItem> PerformanceRows;
    // Output Log: the newest log lines (Label the line, Style its level) and the note beside Clear.
    std::vector<EditorReportItem> OutputLogRows;
    std::string OutputLogNote;
    // Changes: the tab's label with the count, and one row per entity not saved yet (Label its name, Value what
    // changed, Third who did). None greys out Save All and Discard All.
    std::string ChangesTab = "Changes";
    std::vector<EditorReportItem> ChangesRows;
    std::string ChangesNote;
    bool ChangesNone = true;
    // The 3D Viewport: its hint's string key and text style, the frame's panel style (play state, input focus), and
    // the shortcut labels the hint names. Immersive shows the view over the whole window instead of the panels.
    std::string ViewportHint = "editor.viewport.viewer";
    std::string ViewportHintStyle = "editor_muted";
    std::string ViewportFrame = "editor_view_editing";
    std::string HelpKeys;
    std::string ReleaseKeys;
    std::string ImmersiveKeys;
    bool Immersive = false;
    // The bottom panel under the 3D view: its Hide button and the status bar's panel buttons take it out of the layout.
    bool BottomPanelShown = true;
    bool StatusButtonsShown = false;
    std::vector<EditorContentItem> ContentTiles;
    // String key of the line shown when no prefab is listed.
    std::string ContentNote = "editor.field.empty";
    std::string ContentStatus;
    bool ContentShowEngine = false;
    // AI Chat: the agent and mode buttons, the status (string key, its {text}, style), the Stop or Connect button,
    // Undo, how full the agent's context is, the new log errors and warnings, and the conversation rows.
    std::string ChatAgent;
    bool ChatShowAgent = false;
    std::string ChatMode;
    bool ChatShowMode = false;
    std::string ChatStatus = "editor.chat.not_connected";
    std::string ChatStatusStyle = "editor_question";
    std::string ChatButton = "editor.chat.connect";
    std::string ChatButtonTip = "editor.chat.connect_tip";
    bool ChatShowButton = true;
    bool ChatUndoDisabled = true;
    std::string ChatUndoTip;
    bool ChatShowContext = false;
    u64 ChatContextPercent = 0;
    bool ChatShowLog = false;
    u64 ChatLogErrors = 0;
    u64 ChatLogWarnings = 0;
    std::string ChatLogStyle = "editor_question";
    std::vector<EditorChatItem> ChatRows;
    // The modal dialog over the Editor: title, lines (Label, Style), the path field, and the confirm button's label.
    bool DialogShown = false;
    std::string DialogTitle;
    std::vector<EditorReportItem> DialogLines;
    bool DialogShowField = false;
    // String key of what the empty field shows.
    std::string DialogHint = "editor.dialog.path_hint";
    // The rows a search dialog lists (Label, Value beside it, Style the row's panel style).
    bool DialogShowChoices = false;
    std::vector<EditorReportItem> DialogChoices;
    bool DialogShowConfirm = false;
    std::string DialogConfirm;
    bool DialogConfirmDisabled = false;
    // The third button of the unsaved changes dialog.
    bool DialogShowDiscard = false;
    // String key of its label.
    std::string DialogDiscard = "editor.dialog.discard";
    bool DialogShowCancel = true;
    // Editor Preferences: the key list and the line under it.
    bool PreferencesShown = false;
    std::vector<EditorKeyItem> KeyRows;
    std::string PreferencesNote;
    // Project Settings: the categories (Label, Style the row's panel) and the picked one's fields.
    bool ProjectSettingsShown = false;
    std::vector<EditorReportItem> ProjectCategories;
    std::vector<EditorFieldItem> ProjectSettingsRows;
    // The engine help: its topics (Label the title, Style the row's panel) and the open topic's lines (Label, Style).
    bool HelpShown = false;
    std::vector<EditorReportItem> HelpTopics;
    std::vector<EditorReportItem> HelpLines;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

inline constexpr std::string_view EditorShellScreen = "engine://editor/ui/shell.ui.json";

class EditorShell {
public:
    EditorShell();
    ~EditorShell();

    EditorShell(const EditorShell&) = delete;
    EditorShell& operator=(const EditorShell&) = delete;

    [[nodiscard]] core::Result<void> Initialize(runtime::Runtime& Engine);
    void Shutdown();

    [[nodiscard]] EditorShellResource& GetResource() noexcept;

    // Takes the pointer of this frame, and the typed text while one of its fields is edited; returns the actions asked.
    [[nodiscard]] std::vector<ui::UiRequestedAction> HandleInput(const platform::InputFrame& Input);
    // True while one of the shell's text fields is edited: keys are typing, not shortcuts.
    [[nodiscard]] bool IsEditingText() const noexcept;
    // Lays out and draws the shell over a display of Width x Height pixels.
    void Update(f64 DeltaSec, u32 Width, u32 Height);
    [[nodiscard]] const core::UiDrawList& GetDrawList() const noexcept;
    // The texture the shell's TextureNodes named Name show, such as "viewport".
    void SetTexture(core::StringId Name, ui::UiImageInfo Texture);
    // The shapes the shell's DrawingNodes named Name show.
    void SetDrawing(core::StringId Name, ui::UiDrawing Drawing);
    // Focuses the text field named Name, sets its text and starts editing it with the caret at the end.
    void EditText(std::string_view Name, std::string Text);
    // True when the scrolling node named Name shows its end (or has nothing to scroll), as last laid out.
    [[nodiscard]] bool IsScrolledToEnd(std::string_view Name) const;
    // Makes the node named Name a child of Parent; the order of children is that of the screen file.
    void MoveNode(std::string_view Name, std::string_view Parent);
    // Scrolls the node named Name to its end as last laid out.
    void ScrollToEnd(std::string_view Name);
    // Scrolls the node named Name as little as needed to show Top to Bottom of its content, in display pixels.
    void ScrollIntoView(std::string_view Name, f32 TopPixels, f32 BottomPixels);
    void ScrollToStart(std::string_view Name);
    // The menu row's label as shown.
    [[nodiscard]] std::string DescribeMenuItem(const EditorMenuItem& Item) const;
    // Where the pointer was in the last input, in display pixels; nothing while the game holds the mouse.
    [[nodiscard]] std::optional<core::Vec2> GetPointer() const noexcept;

    // The rect of a shell node by name, such as a region page ("page_details"); nothing while it is hidden (its tab
    // is not selected).
    [[nodiscard]] std::optional<ui::UiNodeRect> FindNode(std::string_view Name) const;
    // Current selection, including tab changes since the last layout.
    [[nodiscard]] core::StringId GetSelectedTab(std::string_view Name) const;
    // Brings a page's tab to the front; a page of the bottom panel also shows the panel.
    void SelectPage(std::string_view Page);
    // Runs the shell's own layout actions (the bottom panel's Hide and the status bar's panel buttons); false for an
    // action EditorSession handles.
    [[nodiscard]] bool RunLayoutAction(const ui::UiRequestedAction& Action);
    [[nodiscard]] bool IsMenuOpen() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> Self;
};

}  // namespace plana::editor
