//! What a button of the shell, a menu row and a shortcut do.

use plana_agent::unsaved::WorkLostBy;
use plana_core::json::Json;
use plana_core::math::Vec3;
use plana_core::ui_control::UiControlValue;
use plana_ui::resources::UiRequestedAction;
use plana_world::prefab::authoring::find_instance_of;

use crate::content_kind::describe_file_name;
use crate::context::{EditorContext, Window};
use crate::dialogs::{MakePrefab, MakePrefabVariant, Picker, Rename, RenameEmitter, SavePath};
use crate::gizmo::GizmoMode;
use crate::menus::{list_command_choices, run_menu_row};
use crate::panels::{FIELD_ACTIONS, Panels};
use crate::play::can_stop;
use crate::shell_view::EditorShell;
use crate::shortcuts::ShortcutCommand;

const TOOLBAR_BUTTONS: [(&str, ShortcutCommand); 11] = [
    ("editor.save", ShortcutCommand::SaveScene),
    ("editor.undo", ShortcutCommand::Undo),
    ("editor.redo", ShortcutCommand::Redo),
    ("editor.gizmo_move", ShortcutCommand::GizmoMove),
    ("editor.gizmo_rotate", ShortcutCommand::GizmoRotate),
    ("editor.gizmo_scale", ShortcutCommand::GizmoScale),
    ("editor.play_pause", ShortcutCommand::TogglePause),
    ("editor.stop", ShortcutCommand::StopPlay),
    ("editor.step", ShortcutCommand::StepOneTick),
    ("editor.capture", ShortcutCommand::CaptureViewport),
    ("editor.record", ShortcutCommand::ToggleRecording),
];

/// The buttons in the status bar that open a page of the bottom panel.
const PAGE_BUTTONS: [(&str, &str); 6] = [
    ("editor.bottom_panel_ai_chat", "page_ai_chat"),
    (
        "editor.bottom_panel_content_browser",
        "page_content_browser",
    ),
    ("editor.bottom_panel_output_log", "page_output_log"),
    ("editor.bottom_panel_changes", "page_changes"),
    ("editor.bottom_panel_timeline", "page_timeline"),
    ("editor.bottom_panel_profiler", "page_profiler"),
];

type ShellAction = fn(&mut EditorContext, &mut Panels, &UiRequestedAction);

const SHELL_ACTIONS: &[(&str, ShellAction)] = &[
    ("editor.menu_row", run_menu_row),
    ("editor.bottom_panel_hide", |cx, _, _| {
        cx.shell.view::<EditorShell>().bottom_panel_shown = false;
    }),
    ("editor.preferences_open", |cx, _, _| {
        cx.show_window(Some(Window::Preferences));
    }),
    ("editor.window_close", |cx, _, _| cx.show_window(None)),
    ("editor.gizmo_axes", |cx, _, _| cx.change_gizmo_axes()),
    ("editor.drop_prefab", |cx, panels, asked| {
        cx.drop_on_viewport(panels, &asked.text);
    }),
    ("editor.gizmo_snap", |cx, _, _| {
        let snapping = &mut cx.viewport.snapping;
        snapping.is_on = !snapping.is_on;
    }),
];

/// All that the shell answers itself, for the check of the screens.
pub(crate) fn list_action_names() -> Vec<&'static str> {
    let buttons = TOOLBAR_BUTTONS.iter().map(|(name, _)| *name);
    let pages = PAGE_BUTTONS.iter().map(|(name, _)| *name);
    let own = SHELL_ACTIONS.iter().map(|(name, _)| *name);
    buttons
        .chain(pages)
        .chain(own)
        .chain(FIELD_ACTIONS)
        .collect()
}

pub(crate) fn run_action(cx: &mut EditorContext, panels: &mut Panels, asked: &UiRequestedAction) {
    let name = asked.action.text();
    if let Some((_, command)) = TOOLBAR_BUTTONS.iter().find(|(button, _)| *button == name) {
        run_command(cx, panels, *command);
    } else if let Some((_, page)) = PAGE_BUTTONS.iter().find(|(button, _)| *button == name) {
        cx.shell.select_page(page);
    } else if let Some((_, answer)) = SHELL_ACTIONS.iter().find(|(known, _)| *known == name) {
        answer(cx, panels, asked);
    } else if FIELD_ACTIONS.contains(&name) {
        for panel in panels.all() {
            if panel.run_field_action(cx, asked) {
                break;
            }
        }
    } else {
        for panel in panels.all() {
            if panel.run_action(cx, asked) {
                break;
            }
        }
    }
}

/// An action as a button without a value asks for it.
pub(crate) fn press(name: &str) -> UiRequestedAction {
    UiRequestedAction {
        action: plana_core::string_id::StringId::new(name),
        value: UiControlValue::default(),
        ..UiRequestedAction::default()
    }
}

pub(crate) fn needs_selected(command: ShortcutCommand) -> bool {
    use ShortcutCommand::{
        CopySelected, CutSelected, DeleteSelected, DuplicateSelected, RenameSelected, SnapToFloor,
        ToggleHidden,
    };
    matches!(
        command,
        RenameSelected
            | DuplicateSelected
            | DeleteSelected
            | CopySelected
            | CutSelected
            | SnapToFloor
            | ToggleHidden
    )
}

/// It does something to the scene, which stands behind an open window.
pub(crate) fn acts_on_scene(command: ShortcutCommand) -> bool {
    use ShortcutCommand::{
        FocusSelection, GizmoMove, GizmoRotate, GizmoScale, PasteCopied, SelectAll,
    };
    needs_selected(command)
        || matches!(
            command,
            SelectAll | PasteCopied | FocusSelection | GizmoMove | GizmoRotate | GizmoScale
        )
}

/// Whether its menu row and its button can be pressed.
pub(crate) fn can_run_command(cx: &EditorContext, command: ShortcutCommand) -> bool {
    let undo = cx.commands.undo_stack();
    let is_effect_open = cx.effect.is_some();
    match command {
        ShortcutCommand::Undo => !undo.steps().is_empty(),
        ShortcutCommand::Redo => !undo.undone().is_empty(),
        ShortcutCommand::StopPlay => can_stop(cx.runtime()),
        ShortcutCommand::SelectAll | ShortcutCommand::PasteCopied => !is_effect_open,
        ShortcutCommand::RenameSelected
        | ShortcutCommand::DuplicateSelected
        | ShortcutCommand::DeleteSelected
            if is_effect_open =>
        {
            cx.selected_emitter().is_some()
        }
        _ => !needs_selected(command) || cx.has_selected(),
    }
}

/// It would be done to the file while one is picked in the Content Browser, and files are not edited here.
fn edits_picked_file(command: ShortcutCommand) -> bool {
    use ShortcutCommand::{
        CopySelected, CutSelected, DeleteSelected, DuplicateSelected, RenameSelected,
    };
    matches!(
        command,
        RenameSelected | DuplicateSelected | DeleteSelected | CopySelected | CutSelected
    )
}

pub(crate) fn run_command(cx: &mut EditorContext, panels: &mut Panels, command: ShortcutCommand) {
    use ShortcutCommand as Command;
    if let Some(file) = cx.desk.picked_file.clone()
        && edits_picked_file(command)
    {
        let name = describe_file_name(&file);
        cx.say_with("editor.status.file_picked", [("name", name.into())]);
        return;
    }
    match command {
        Command::ShowHelp => cx.toggle_window(Window::Help),
        Command::OpenPreferences => cx.toggle_window(Window::Preferences),
        Command::OpenProjectSettings => cx.toggle_window(Window::ProjectSettings),
        Command::SearchCommands => {
            let title = cx.text("editor.dialog.search_commands");
            let choices = list_command_choices(cx);
            cx.open_dialog(Picker {
                title,
                confirm: "editor.dialog.run",
                choices,
                clear: None,
            });
        }
        Command::SaveScene if panels.dialog.is_open() => panels.dialog.confirm_saving(cx),
        Command::SaveScene => {
            cx.finish_typing();
            cx.later(|cx, _| cx.save_or_ask_where());
        }
        Command::ReloadAll => {
            panels.content_browser.retry_thumbnails();
            cx.runtime_mut().reload_all_files();
            cx.say("editor.status.reloading");
        }

        Command::TogglePause => cx.toggle_pause(),
        Command::StopPlay => cx.stop_play(),
        Command::StepOneTick => cx.step_one_tick(),
        Command::StepBackOneTick => cx.step_back_one_tick(),
        Command::PlaySlower | Command::PlayFaster => cx.change_play_speed(command),

        Command::Undo | Command::Redo => cx.take_back_edit(command),
        Command::RenameSelected => cx.rename_selected(),
        Command::DuplicateSelected => cx.duplicate_selected(),
        Command::DeleteSelected => cx.delete_selected(),
        Command::CopySelected => {
            cx.copy_selected();
        }
        Command::CutSelected => {
            if cx.copy_selected() {
                cx.delete_selected();
            }
        }
        Command::PasteCopied => cx.paste_copied(),
        Command::SelectAll if cx.effect.is_some() => {}
        Command::SelectAll => panels.outliner.select_all(cx),
        Command::ToggleHidden => {
            if let Some(entity) = cx.require_selected() {
                panels.outliner.toggle_visibility(cx, entity);
            }
        }

        Command::ReleaseViewportFocus => cx.desk.viewport_has_focus = false,
        Command::ToggleImmersive => {
            let is_immersive = cx.desk.is_immersive();
            cx.set_immersive(!is_immersive);
        }

        Command::CycleVisualization => cx.cycle_visualization(),
        Command::ViewWireframe
        | Command::ViewUnlit
        | Command::ViewLit
        | Command::ViewDetailLighting
        | Command::ViewLightingOnly
        | Command::ViewLightComplexity => cx.show_visualization_of(command),
        Command::ToggleDebugDraw => cx.toggle_debug_lines(),
        Command::FocusSelection => cx.focus_selected(),
        Command::ViewPerspective => {
            let viewer = cx.runtime_mut().viewer_camera_mut();
            viewer.look_in_perspective();
        }
        Command::ViewTop => cx.look_along(-Vec3::UP),
        Command::ViewFront => cx.look_along(Vec3::FORWARD),
        Command::ViewSide => cx.look_along(-Vec3::RIGHT),
        Command::SnapToFloor => {
            // End in the Outliner goes to its last row.
            if !cx.desk.was_pressed_on_outliner && cx.require_selected().is_some() {
                cx.snap_selected_to_floor();
            }
        }
        Command::GizmoMove => cx.viewport.set_gizmo_mode(GizmoMode::Move),
        Command::GizmoRotate => cx.viewport.set_gizmo_mode(GizmoMode::Rotate),
        Command::GizmoScale => cx.viewport.set_gizmo_mode(GizmoMode::Scale),

        Command::CaptureViewport => cx.capture_viewport(),
        Command::ToggleRecording => cx.toggle_recording(),

        Command::NewAiChat => {
            cx.set_immersive(false);
            cx.shell.select_page("page_ai_chat");
            cx.desk.viewport_has_focus = false;
            panels.ai_chat.ask_for_new_chat(cx, None);
        }
    }
}

impl EditorContext<'_> {
    /// Asks for a path only when there is something that a scene file must hold.
    fn save_or_ask_where(&mut self) {
        if self.runtime().scene_path().is_some() || self.has_only_settings_to_save() {
            self.save_all();
        } else {
            self.open_dialog(SavePath::new(None));
        }
    }

    pub(crate) fn rename_selected(&mut self) {
        if let Some(name) = self.selected_emitter().map(str::to_owned) {
            self.open_dialog(RenameEmitter { name });
            return;
        }
        if let Some(target) = self.require_selected_uuid() {
            self.open_dialog(Rename { target });
        }
    }
    pub(crate) fn make_prefab_of_selected(&mut self) {
        if self.runtime().has_play_started() {
            self.say("editor.status.stop_before_prefab");
        } else if let Some(target) = self.require_selected_uuid() {
            self.open_dialog(MakePrefab { target });
        }
    }
    /// The prefab file that a variant of the selected instance, or of the open prefab, changes.
    pub(crate) fn find_variant_base(&self) -> Option<String> {
        let selected = self.selection.active();
        let instance = selected.and_then(|entity| find_instance_of(self.world(), entity));
        if let Some(instance) = instance {
            return Some(instance.prefab.as_str().to_owned());
        }
        let runtime = self.runtime();
        runtime.find_open_prefab_root()?;
        runtime.scene_path().map(str::to_owned)
    }
    pub(crate) fn make_variant_of_selected(&mut self) {
        match self.find_variant_base() {
            Some(base) => self.open_dialog(MakePrefabVariant { base }),
            None => self.say("editor.status.select_instance"),
        }
    }

    pub(crate) fn ask_to_quit(&mut self) {
        // The question would stay unseen in a minimized window.
        self.runtime_mut().platform().raise_window();
        self.ask_about_unsaved(WorkLostBy::Quitting, |cx, _| {
            cx.runtime_mut().platform().request_quit();
        });
    }
    pub(crate) fn make_new_scene(&mut self) {
        self.ask_about_unsaved(WorkLostBy::OpeningAnotherScene, |cx, _| {
            if cx.run("scene_new", &Json::object()) {
                cx.pause_new_scene();
                cx.selection.clear();
                cx.say("editor.status.new_scene");
            }
        });
    }
}
