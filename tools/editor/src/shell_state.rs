//! What the Main Toolbar and the status bar show.

use std::path::Path;

use plana_core::math::Vec2;
use plana_core::reflect::NamedEnum as _;
use plana_core::string_id::StringId;
use plana_core::uuid::Uuid;
use plana_render::settings::VisualizationMode;
use plana_ui::values::UiLength;

use crate::commands::can_run_command;
use crate::content_kind::describe_file_name;
use crate::context::EditorContext;
use crate::git_checkout::read_git_checkout;
use crate::gizmo::GizmoMode;
use crate::names::entity_label;
use crate::play::PlayState;
use crate::shell_view::EditorShell;
use crate::shortcuts::ShortcutCommand;

const STATUS_DIVIDER: &str = "  |  ";

/// Shown beside the pointer.
fn show_dragged(cx: &mut EditorContext) {
    const BESIDE_POINTER: Vec2 = Vec2::new(14.0, 10.0);
    let dragged = cx.shell.dragged().zip(cx.shell.pointer());
    let shown = dragged.map(|(dragged, pointer)| {
        let world = cx.world();
        let entity = Uuid::parse(dragged).and_then(|uuid| world.entities().find_by_uuid(uuid));
        let text = entity.map_or_else(
            || describe_file_name(dragged).to_owned(),
            |entity| entity_label(world, entity),
        );
        (text, pointer / cx.shell.scale() + BESIDE_POINTER)
    });
    let view = cx.shell.view::<EditorShell>();
    view.dragged_shown = shown.is_some();
    if let Some((text, place)) = shown {
        view.dragged = text;
        view.dragged_left = UiLength::Px(place.x.round());
        view.dragged_top = UiLength::Px(place.y.round());
    }
}

pub(crate) fn show_git_checkout(cx: &mut EditorContext) {
    let scenes = format!("{}://scenes/", cx.new_file_mount());
    let scenes = cx.runtime().files().resolve_mounted_write_path(&scenes);
    let checkout = scenes
        .as_deref()
        .and_then(|folder: &Path| read_git_checkout(folder));
    let view = cx.shell.view::<EditorShell>();
    let [status, style, icon_style] = if checkout.is_some() {
        ["editor.text", "editor_body", "editor_icon_play"]
    } else {
        [
            "editor.git.not_connected",
            "editor_muted",
            "editor_icon_muted",
        ]
    };
    view.git_status = StringId::new(status);
    view.git_status_style = StringId::new(style);
    view.git_icon_style = StringId::new(icon_style);
    view.git_checkout = checkout
        .map(|git| format!("{} / {}", git.repository, git.branch))
        .unwrap_or_default();
}

fn describe_status(cx: &EditorContext) -> String {
    let mut parts = vec![cx.status.text.clone()];
    parts.extend(cx.describe_recording());
    let mode = cx.visualization_mode();
    if mode != VisualizationMode::default() {
        let mode = [("mode", mode.name().into())];
        parts.push(cx.text_with("editor.status.view_mode", mode));
    }
    let speed = cx.runtime().play_speed();
    if speed != 1.0 {
        let speed = [("speed", speed.to_string().into())];
        parts.push(cx.text_with("editor.status.play_speed", speed));
    }
    if let Some(module) = cx.missing_game_module() {
        let module = [("module", module.into())];
        parts.push(cx.text_with("editor.status.module_missing", module));
    }
    parts.retain(|part| !part.is_empty());
    parts.join(STATUS_DIVIDER)
}

#[expect(clippy::too_many_lines)]
pub(crate) fn update_shell(cx: &mut EditorContext) {
    show_dragged(cx);
    cx.move_open_window();
    let play = cx.play_state();
    let is_playing = play == PlayState::Playing;
    let [
        save,
        undo,
        redo,
        toggle,
        stop,
        step,
        step_back,
        capture,
        record,
        gizmo_move,
        gizmo_rotate,
        gizmo_scale,
    ] = [
        ShortcutCommand::SaveScene,
        ShortcutCommand::Undo,
        ShortcutCommand::Redo,
        ShortcutCommand::TogglePause,
        ShortcutCommand::StopPlay,
        ShortcutCommand::StepOneTick,
        ShortcutCommand::StepBackOneTick,
        ShortcutCommand::CaptureViewport,
        ShortcutCommand::ToggleRecording,
        ShortcutCommand::GizmoMove,
        ShortcutCommand::GizmoRotate,
        ShortcutCommand::GizmoScale,
    ]
    .map(|command| cx.describe_key(command));
    let [can_undo, can_redo, can_stop] = [
        ShortcutCommand::Undo,
        ShortcutCommand::Redo,
        ShortcutCommand::StopPlay,
    ]
    .map(|command| can_run_command(cx, command));
    let problems = cx.runtime().file_problems().len();
    let file_problems = cx.text_with("editor.status.file_problems", [("count", problems.into())]);
    let status = describe_status(cx);
    let is_error = cx.status.is_error;
    let is_immersive = cx.desk.is_immersive();
    let gizmo = cx.viewport.gizmo;
    let is_filming = cx.commands.is_filming();

    let view = cx.shell.view::<EditorShell>();
    view.immersive = is_immersive;
    let (icon, tip) = if is_playing {
        ("editor.icon.pause", "editor.tip.pause")
    } else {
        ("editor.icon.play", "editor.tip.play")
    };
    view.play_icon = StringId::new(icon);
    view.play_tip = StringId::new(tip);
    view.save_keys = save;
    view.undo_keys = undo;
    view.redo_keys = redo;
    view.play_keys = toggle;
    view.stop_keys = stop;
    view.step_keys = step;
    view.step_back_keys = step_back;
    view.capture_keys = capture;
    view.record_keys = record;
    let [icon, style, tip] = if is_filming {
        [
            "editor.icon.record_stop",
            "editor_icon_recording",
            "editor.tip.record_stop",
        ]
    } else {
        ["editor.icon.record", "editor_icon", "editor.tip.record"]
    };
    view.record_icon = StringId::new(icon);
    view.record_icon_style = StringId::new(style);
    view.record_tip = StringId::new(tip);
    view.gizmo_move_keys = gizmo_move;
    view.gizmo_rotate_keys = gizmo_rotate;
    view.gizmo_scale_keys = gizmo_scale;
    view.gizmo_move_on = gizmo.mode == GizmoMode::Move;
    view.gizmo_rotate_on = gizmo.mode == GizmoMode::Rotate;
    view.gizmo_scale_on = gizmo.mode == GizmoMode::Scale;
    let (axes_icon, axes_tip) = if gizmo.local_axes {
        ("editor.icon.axes_local", "editor.tip.axes_local")
    } else {
        ("editor.icon.axes_world", "editor.tip.axes_world")
    };
    view.gizmo_axes_icon = StringId::new(axes_icon);
    view.gizmo_axes_tip = StringId::new(axes_tip);
    view.snap_on = cx.viewport.snapping.is_on;
    view.undo_disabled = !can_undo;
    view.redo_disabled = !can_redo;
    view.stop_disabled = !can_stop;
    let (state, style) = match play {
        PlayState::Editing => ("editor.state.editing", "editor_muted"),
        PlayState::Playing => ("editor.state.playing", "editor_playing"),
        PlayState::Paused => ("editor.state.paused", "editor_paused"),
    };
    view.play_state = StringId::new(state);
    view.play_state_style = StringId::new(style);
    view.status_buttons_shown = !view.bottom_panel_shown;
    view.file_problems_shown = problems > 0;
    view.file_problems = file_problems;
    view.status = status;
    view.status_style = StringId::new(if is_error {
        "editor_error"
    } else {
        "editor_muted"
    });
}
