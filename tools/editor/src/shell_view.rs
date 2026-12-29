//! What `shell.ui.json` shows: the menu bar, the Main Toolbar, the frame of the 3D Viewport and the status bar.

use plana_core::string_id::StringId;
use plana_ui::values::UiLength;
use plana_world::{Reflect, Resource};

/// One row of a menu
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct EditorMenuItem {
    /// String key of the icon before the label
    pub icon: StringId,
    /// String key
    pub label: StringId,
    /// Tells it from the rows with the same label
    pub key: String,
    /// The {text} of the label
    pub text: String,
    /// The shortcut at the right
    pub keys: String,
    pub checked: bool,
    pub disabled: bool,
    /// A line above the row
    pub group_start: bool,
}

/// A line of a report, with up to four columns
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct EditorReportItem {
    /// The row's screen; empty = the list's own
    pub template: String,
    pub label: String,
    pub value: String,
    pub third: String,
    pub fourth: String,
    /// How much of a bar is filled
    #[field(default = UiLength::Percent(0.0))]
    pub fill: UiLength,
    #[field(default = StringId::new("editor_body"))]
    pub style: StringId,
}

/// What the Editor's frame around the panels shows
#[derive(Clone, Debug, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
pub struct EditorShell {
    pub file_menu: Vec<EditorMenuItem>,
    pub edit_menu: Vec<EditorMenuItem>,
    pub create_menu: Vec<EditorMenuItem>,
    pub view_menu: Vec<EditorMenuItem>,
    pub visualization_menu: Vec<EditorMenuItem>,
    pub show_menu: Vec<EditorMenuItem>,
    pub window_menu: Vec<EditorMenuItem>,
    pub help_menu: Vec<EditorMenuItem>,
    pub play_options_menu: Vec<EditorMenuItem>,
    pub snap_menu: Vec<EditorMenuItem>,
    /// Opened by a right click on a row of the Outliner
    pub selected_menu: Vec<EditorMenuItem>,
    /// Opened by a right click on a tile of the Content Browser
    pub content_menu: Vec<EditorMenuItem>,

    pub save_keys: String,
    pub undo_keys: String,
    pub redo_keys: String,
    #[field(default = true)]
    pub undo_disabled: bool,
    #[field(default = true)]
    pub redo_disabled: bool,
    pub capture_keys: String,
    pub record_keys: String,
    #[field(default = StringId::new("editor.icon.record"))]
    pub record_icon: StringId,
    #[field(default = StringId::new("editor_icon"))]
    pub record_icon_style: StringId,
    #[field(default = StringId::new("editor.tip.record"))]
    pub record_tip: StringId,

    #[field(default = true)]
    pub gizmo_move_on: bool,
    pub gizmo_rotate_on: bool,
    pub gizmo_scale_on: bool,
    pub gizmo_move_keys: String,
    pub gizmo_rotate_keys: String,
    pub gizmo_scale_keys: String,
    #[field(default = StringId::new("editor.icon.axes_world"))]
    pub gizmo_axes_icon: StringId,
    #[field(default = StringId::new("editor.tip.axes_world"))]
    pub gizmo_axes_tip: StringId,
    pub snap_on: bool,

    #[field(default = StringId::new("editor.icon.play"))]
    pub play_icon: StringId,
    #[field(default = StringId::new("editor.tip.play"))]
    pub play_tip: StringId,
    pub play_keys: String,
    pub stop_keys: String,
    #[field(default = true)]
    pub stop_disabled: bool,
    pub step_keys: String,
    pub step_back_keys: String,
    #[field(default = StringId::new("editor.state.editing"))]
    pub play_state: StringId,
    #[field(default = StringId::new("editor_muted"))]
    pub play_state_style: StringId,

    /// What happened last
    pub status: String,
    #[field(default = StringId::new("editor_muted"))]
    pub status_style: StringId,
    /// The Git checkout that the game's content is in
    #[field(default = StringId::new("editor.git.not_connected"))]
    pub git_status: StringId,
    pub git_checkout: String,
    #[field(default = StringId::new("editor_muted"))]
    pub git_status_style: StringId,
    #[field(default = StringId::new("editor_icon_muted"))]
    pub git_icon_style: StringId,
    /// How many files are broken or gone
    pub file_problems: String,
    pub file_problems_shown: bool,

    #[field(default = StringId::new("editor.viewport.viewer"))]
    pub viewport_hint: StringId,
    #[field(default = StringId::new("editor_muted"))]
    pub viewport_hint_style: StringId,
    #[field(default = StringId::new("editor_view_editing"))]
    pub viewport_frame: StringId,
    pub help_keys: String,
    pub release_keys: String,
    pub pause_keys: String,
    pub immersive_keys: String,
    /// The 3D Viewport over the whole window
    pub immersive: bool,

    /// Of the windows for preferences, project settings and help
    #[field(default = UiLength::Px(0.0))]
    pub window_left: UiLength,
    #[field(default = UiLength::Px(0.0))]
    pub window_top: UiLength,

    #[field(default = true)]
    pub bottom_panel_shown: bool,
    /// The buttons that bring the bottom panel back
    pub status_buttons_shown: bool,

    /// What is dragged, beside the pointer
    pub dragged: String,
    #[field(default = UiLength::Px(0.0))]
    pub dragged_left: UiLength,
    #[field(default = UiLength::Px(0.0))]
    pub dragged_top: UiLength,
    pub dragged_shown: bool,
}
