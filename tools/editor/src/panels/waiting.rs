//! What the shell's screen names of panels that are not ported yet. Whoever ports one takes its names out of here.

use plana_core::string_id::StringId;
use plana_world::world::World;
use plana_world::{Reflect, Resource};

use crate::shortcuts::ShortcutCommand as Command;

/// What the Changes page shows
#[derive(Clone, Debug, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
struct EditorChanges {
    tab: String,
}

/// What the AI Chat page shows
#[derive(Clone, Debug, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
struct EditorChat {
    #[field(default = StringId::new("editor.chat.not_connected"))]
    status: StringId,
    status_text: String,
    #[field(default = StringId::new("editor_question"))]
    status_style: StringId,
    #[field(default = StringId::new("editor_icon_muted"))]
    status_icon_style: StringId,
}

/// What the Output Log page shows
#[derive(Clone, Debug, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
struct EditorOutputLog {
    tab_label: String,
    #[field(default = StringId::new("editor_body"))]
    tab_style: StringId,
}

pub(crate) fn register_views(views: &mut World) {
    views.register_game_resource::<EditorChanges>();
    views.register_game_resource::<EditorChat>();
    views.register_game_resource::<EditorOutputLog>();
}

pub(crate) const ACTIONS: &[&str] = &[
    "editor.drop_prefab",
    "editor.gizmo_axes",
    "editor.gizmo_snap",
    "editor.output_log_problems",
];

pub(crate) const COMMANDS: &[Command] = &[
    Command::CycleVisualization,
    Command::ToggleDebugDraw,
    Command::FocusSelection,
    Command::NewAiChat,
    Command::GizmoMove,
    Command::GizmoRotate,
    Command::GizmoScale,
    Command::CaptureViewport,
    Command::ToggleRecording,
    Command::ViewWireframe,
    Command::ViewUnlit,
    Command::ViewLit,
    Command::ViewDetailLighting,
    Command::ViewLightingOnly,
    Command::ViewLightComplexity,
    Command::ViewPerspective,
    Command::ViewTop,
    Command::ViewFront,
    Command::ViewSide,
    Command::SnapToFloor,
];
