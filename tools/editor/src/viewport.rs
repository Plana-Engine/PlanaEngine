//! The 3D Viewport: where it is, and whether it has the keys.

use plana_core::string_id::StringId;
use plana_platform::input::{InputFrame, KeyCode};
use plana_runtime::runtime::GameViewArea;
use plana_world::world_systems::choose_active_camera;

use crate::context::EditorContext;
use crate::panels::Panels;
use crate::play::PlayState;
use crate::shell_view::EditorShell;
use crate::shortcuts::ShortcutCommand;

fn is_pointer_on_viewport(cx: &EditorContext, panels: &Panels) -> bool {
    cx.desk.is_immersive()
        || !cx.shell.is_menu_open()
            && !panels.dialog.is_open()
            && cx.shell.is_pointer_on("viewport_image")
            && !cx.is_pointer_on_window()
}

/// A click on the 3D Viewport gives it the keys, and a click elsewhere takes them away.
pub(crate) fn update_viewport_focus(cx: &mut EditorContext, panels: &Panels, input: &InputFrame) {
    let buttons = [
        KeyCode::MouseLeft,
        KeyCode::MouseRight,
        KeyCode::MouseMiddle,
    ];
    let is_clicked = buttons.iter().any(|button| input.was_key_pressed(*button));
    if is_clicked && is_pointer_on_viewport(cx, panels) {
        cx.finish_typing();
        cx.desk.viewport_has_focus = true;
        return;
    }
    let is_typing = cx.shell.typed_field().is_some();
    let window = cx.runtime_mut().platform();
    let is_clicked_elsewhere = is_clicked && !window.is_mouse_locked();
    if is_clicked_elsewhere || !window.has_window_focus() || is_typing {
        cx.desk.viewport_has_focus = false;
    }
}

/// After the layout, so that the game is drawn where the 3D Viewport is now.
pub(crate) fn place_viewport(cx: &mut EditorContext) {
    let image = if cx.desk.is_immersive() {
        "immersive_image"
    } else {
        "viewport_image"
    };
    let window = cx.shell.display_pixels();
    let area = cx.shell.find_node(image).map(|image| GameViewArea {
        min: image.min_pixels / window,
        size: image.size_pixels / window,
    });
    if area.is_none() {
        cx.desk.viewport_has_focus = false;
    }
    cx.runtime_mut().set_game_view_area(area);
}

pub(crate) fn update_viewport_hint(cx: &mut EditorContext) {
    let play = cx.play_state();
    let has_focus = cx.desk.viewport_has_focus;
    let has_no_camera =
        play == PlayState::Playing && choose_active_camera(cx.world()).entity.is_none();
    let hint = match (play, has_focus) {
        _ if has_no_camera => "editor.viewport.no_camera",
        (PlayState::Playing, true) => "editor.viewport.game_focused",
        (PlayState::Playing, false) => "editor.viewport.game",
        (PlayState::Paused, _) => "editor.viewport.paused",
        (PlayState::Editing, true) => "editor.viewport.viewer_focused",
        (PlayState::Editing, false) => "editor.viewport.viewer",
    };
    let frame = match (play, has_focus) {
        (PlayState::Playing, _) => "editor_view_playing",
        (PlayState::Paused, _) => "editor_view_paused",
        (PlayState::Editing, true) => "editor_view_focused",
        (PlayState::Editing, false) => "editor_view_editing",
    };
    let help_keys = cx.describe_key(ShortcutCommand::ShowHelp);
    let release_keys = cx.describe_key(ShortcutCommand::ReleaseViewportFocus);
    let immersive_keys = cx.describe_key(ShortcutCommand::ToggleImmersive);
    let pause = cx
        .preferences
        .keys
        .find_chord_in_game(ShortcutCommand::TogglePause);
    let pause_keys = pause.map_or_else(
        || cx.text("editor.shortcut.no_key"),
        |chord| chord.to_string(),
    );
    let view = cx.shell.view::<EditorShell>();
    view.viewport_hint = StringId::new(hint);
    view.viewport_hint_style = StringId::new(if has_focus {
        "editor_body"
    } else {
        "editor_muted"
    });
    view.viewport_frame = StringId::new(frame);
    view.help_keys = help_keys;
    view.release_keys = release_keys;
    view.immersive_keys = immersive_keys;
    view.pause_keys = pause_keys;
}
