#pragma once

// The Editor's frame drawn with plana::ui: the menu bar, the Main Toolbar (save, undo, play controls), the fixed panel
// regions (tab rows and splitters) and the status bar from engine://editor/ui/shell.ui.json, with every panel's own
// screen in its place (ShellPanel). The 3D view fills the
// center over the bottom panel (AI Chat, Content Browser, Output Log, Changes, Timeline, Profiler), which
// can be hidden (the status bar then shows the buttons that bring it back); the right column stacks Outliner and
// Details / Env. Mixer / Project Settings. It has its own UiWorld, which reads EditorShellResource and the
// panels' resources from a small world of its own (UiBind), and draws on the Tools layer. Every panel is one of its
// pages; the 3D view is a TextureNode, and the dialogs, Editor Preferences and the engine help lie over the regions.

#include <array>
#include <functional>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/core/UiDrawList.h"
#include "plana/platform/InputFrame.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/GameResource.h"
#include "plana/world/World.h"

namespace plana::runtime {
class Runtime;
}

namespace plana::editor {

// One row of a shell menu: Label is a string-table key, Text its {text} argument (a scene path, a mode name), Keys
// the shortcut shown on the right. GroupStart draws a line above the row.
struct EditorMenuItem {
    // String key of the icon before the label; only the Create menu's rows show one.
    std::string Icon;
    std::string Label;
    std::string Text;
    std::string Keys;
    bool Checked = false;
    bool Disabled = false;
    bool GroupStart = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// A menu row and what choosing it does.
struct ShellMenuRow {
    EditorMenuItem Item;
    std::function<void()> Run;
};

// What shell.ui.json shows; EditorSession rewrites it every frame. What a panel shows is in the panel's header.
struct EditorShellResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;

    // The menu bar's menus (File, Edit, Create, View, Window, Help), their submenus and the Main Toolbar's play
    // options.
    std::vector<EditorMenuItem> FileMenu;
    std::vector<EditorMenuItem> EditMenu;
    std::vector<EditorMenuItem> CreateMenu;
    std::vector<EditorMenuItem> ViewMenu;
    std::vector<EditorMenuItem> VisualizationMenu;
    std::vector<EditorMenuItem> ShowMenu;
    std::vector<EditorMenuItem> WindowMenu;
    std::vector<EditorMenuItem> HelpMenu;
    std::vector<EditorMenuItem> PlayOptionsMenu;
    std::vector<EditorMenuItem> SnapMenu;
    // Opened by a right click on a row of the Outliner or a tile of the Content Browser.
    std::vector<EditorMenuItem> SelectedMenu;
    std::vector<EditorMenuItem> ContentMenu;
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
    std::string StepBackKeys;
    std::string PlayState = "editor.state.editing";
    std::string PlayStateStyle = "editor_muted";
    // Status line: the last Editor message, the tick, and the visualization mode and play speed when not the default.
    std::string Status;
    std::string StatusStyle = "editor_muted";
    // The Git checkout the game's content is in ("PlanaEngine / main").
    std::string GitStatus = "editor.git.not_connected";
    std::string GitCheckout;
    std::string GitStatusStyle = "editor_muted";
    std::string GitIconStyle = "editor_icon_muted";
    // How many files are broken or gone, until they load.
    std::string FileProblems;
    bool FileProblemsShown = false;
    // The 3D Viewport: its hint's string key and text style, the frame's panel style (play state, input focus), and
    // the shortcut labels the hint names. Immersive shows the view over the whole window instead of the panels.
    std::string ViewportHint = "editor.viewport.viewer";
    std::string ViewportHintStyle = "editor_muted";
    std::string ViewportFrame = "editor_view_editing";
    std::string HelpKeys;
    std::string ReleaseKeys;
    std::string PauseKeys;
    std::string WindowLeft = "0px";
    std::string WindowTop = "0px";
    std::string ImmersiveKeys;
    bool Immersive = false;
    // The bottom panel under the 3D view: its Hide button and the status bar's panel buttons take it out of the layout.
    bool BottomPanelShown = true;
    bool StatusButtonsShown = false;
    // What is being dragged, beside the pointer.
    std::string Dragged;
    std::string DraggedLeft = "0px";
    std::string DraggedTop = "0px";
    bool DraggedShown = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct EditorLayout;

inline constexpr std::string_view EditorShellScreen = "engine://editor/ui/shell.ui.json";

class EditorShell {
public:
    EditorShell();
    ~EditorShell();

    EditorShell(const EditorShell&) = delete;
    EditorShell& operator=(const EditorShell&) = delete;

    // ActionNames: every action the screens may name.
    [[nodiscard]] core::Result<void> Initialize(runtime::Runtime& Engine, std::vector<core::StringId> ActionNames);
    void Shutdown();

    // What the shell, or the panel whose resource is named, shows.
    template <typename ResourceType = EditorShellResource>
    [[nodiscard]] ResourceType& GetResource() noexcept {
        return *GetState().TryGetResource<ResourceType>();
    }

    // Takes the pointer of this frame, and the typed text while one of its fields is edited; returns the actions asked.
    // Before HandleInput, also in a frame that skips it.
    void ReadPointer(const platform::InputFrame& Input);
    // Nothing is under the pointer any more, so no tooltip stays open.
    void LeavePointer();
    [[nodiscard]] std::vector<ui::UiRequestedAction> HandleInput(const platform::InputFrame& Input);
    // The file path or entity uuid being dragged.
    [[nodiscard]] const std::optional<std::string>& GetDragged() const noexcept;
    // Window pixels of one px of the shell's screens.
    [[nodiscard]] f32 GetScale() const;
    // The left button went down on the node named Name and is still down.
    [[nodiscard]] bool IsHeld(std::string_view Name) const;
    // True while one of the shell's text fields is edited: keys are typing, not shortcuts.
    [[nodiscard]] bool IsEditingText() const noexcept;
    // Whether the text field with the focus has any text.
    [[nodiscard]] bool HoldsText() const;
    // Whether it took typing back that a redo types again.
    [[nodiscard]] bool HasUndoneTyping() const;
    [[nodiscard]] bool IsPointerOn(std::string_view Name) const;
    // Leaves the field being typed in, as a click elsewhere does, and gives what it asks for.
    [[nodiscard]] std::vector<ui::UiRequestedAction> FinishTyping();
    // Lays out and draws the shell over the whole display.
    void Update(f64 DeltaSec);
    [[nodiscard]] const core::UiDrawList& GetDrawList() const noexcept;
    // The sizes, tabs and shown panels a person changed, and back.
    void SaveLayout(EditorLayout& Layout) const;
    void RestoreLayout(const EditorLayout& Layout);
    // The texture the shell's TextureNodes named Name show, such as "viewport".
    void SetTexture(core::StringId Name, ui::UiImageInfo Texture);
    // The shapes the shell's DrawingNodes named Name show.
    void SetDrawing(core::StringId Name, ui::UiDrawing Drawing);
    // Focuses the text field named Name, sets its text (without Text it keeps what it holds) and starts editing it with
    // the caret at the end.
    void EditText(std::string_view Name, std::optional<std::string> Text);
    // Adds a line to the text field named Name; the focus and the caret stay where they are.
    void AddFieldLine(std::string_view Name, std::string_view Line);
    [[nodiscard]] std::string GetFieldText(std::string_view Name) const;
    // True when the scrolling node named Name shows its end (or has nothing to scroll), as last laid out.
    [[nodiscard]] bool IsScrolledToEnd(std::string_view Name) const;
    // Makes the node named Name a child of Parent; the order of children is that of the screen file.
    void MoveNode(std::string_view Name, std::string_view Parent);
    // Scrolls the node named Name to its end as last laid out.
    void ScrollToEnd(std::string_view Name);
    // Scrolls the node named Name as little as needed to show Top to Bottom of its content, in display pixels.
    void ScrollIntoView(std::string_view Name, f32 TopPixels, f32 BottomPixels);
    void ScrollToStart(std::string_view Name);
    // How far the node named Name is scrolled down, in display pixels.
    [[nodiscard]] f32 GetScrollPixels(std::string_view Name) const;
    // The languages the Editor has string tables for: code and its own name, English first.
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 2> Languages = {{
        {"en", "English"},
        {"ko", "한국어"},
    }};
    // Shows the Editor in one of Languages.
    [[nodiscard]] core::Result<void> SetLanguage(std::string_view Language);
    [[nodiscard]] std::string_view GetLanguage() const;
    // The text of a string key in the shown language, with its {arguments} filled in.
    [[nodiscard]] std::string Translate(
        std::string_view Key,
        std::initializer_list<std::pair<std::string_view, core::Json>> Args = {}
    ) const;
    // The menu row's label as shown.
    [[nodiscard]] std::string DescribeMenuItem(const EditorMenuItem& Item) const;
    // Where the pointer was in the last input, in display pixels; nothing while the game holds the mouse.
    [[nodiscard]] std::optional<core::Vec2> TryGetPointer() const noexcept;

    // The rect of a shell node by name, such as a region page ("page_details"); nothing while it is hidden (its tab
    // is not selected).
    [[nodiscard]] std::optional<ui::UiNodeRect> FindNode(std::string_view Name) const;
    // Current selection, including tab changes since the last layout.
    [[nodiscard]] core::StringId GetSelectedTab(std::string_view Name) const;
    // Brings a page's tab to the front; a page of the bottom panel also shows the panel.
    void SelectPage(std::string_view Page);
    // A menu or a drop-down list is open: the arrow keys, Enter and Escape are its.
    [[nodiscard]] bool IsMenuOpen() const noexcept;

private:
    [[nodiscard]] world::World& GetState() noexcept;

    struct Impl;
    std::unique_ptr<Impl> Self;
};

}  // namespace plana::editor
