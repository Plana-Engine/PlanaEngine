//! What every part of the Editor works with.

use std::collections::VecDeque;

use log::info;
use plana_agent::{EditSource, EditorCommands};
use plana_core::error::Result;
use plana_core::input::KeySet;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::Vec2;
use plana_core::reflect::{FieldFilter, Reflect as _};
use plana_core::uuid::Uuid;
use plana_runtime::runtime::Runtime;
use plana_ui::values::UiLength;
use plana_world::components::{ChildOf, Name};
use plana_world::entity::EntityId;
use plana_world::world::World;

use crate::commands::run_action;
use crate::dialogs::{Dialog, FileImports};
use crate::effects::OpenEffect;
use crate::entity_links::LinkField;
use crate::fields::FieldEditing;
use crate::file_windows::FileWindows;
use crate::layout::Layout;
use crate::next_run::ProgramStart;
use crate::panels::Panels;
use crate::pointer_drag::PointerDrag;
use crate::preferences::Preferences;
use crate::rebuild::Rebuild;
use crate::selection::Selection;
use crate::shell::Shell;
use crate::shell_view::EditorShell;
use crate::shortcuts::ShortcutCommand;
use crate::viewport::Viewport;

/// Work that also needs the panels. It runs right after the action or the shortcut that asked for it.
pub type EditorTask = Box<dyn FnOnce(&mut EditorContext, &mut Panels)>;

/// A window over the panels.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Window {
    Preferences,
    ProjectSettings,
    Help,
}

impl Window {
    /// Its node in the screens.
    pub(crate) fn node(self) -> &'static str {
        match self {
            Self::Preferences => "preferences_window",
            Self::ProjectSettings => "project_settings_window",
            Self::Help => "help_window",
        }
    }
}

/// What is in front, and who has the keys.
#[derive(Default)]
pub struct Desk {
    pub open_window: Option<Window>,
    /// Only the 3D Viewport shows, over the whole screen.
    is_immersive: bool,
    was_full_screen: bool,
    /// How far the open window was moved, in px of the screens, and where in it the pointer holds it.
    window_offset: Vec2,
    window_grab: Option<Vec2>,
    /// The time that the Editor has shown frames.
    pub now_sec: f64,
    pub viewport_has_focus: bool,
    /// The keys that were down at the last press of a mouse button: a click counts them, also when they are let go
    /// before it ends.
    pub keys_at_press: KeySet,
    /// When the frame began: a click on a menu is over once the menu closed, and is none on what was behind it.
    pub(crate) was_menu_open: bool,
    /// The left button is held.
    pub(crate) is_pointer_down: bool,
    /// The last press of the left button was on the page of the Outliner.
    pub(crate) was_pressed_on_outliner: bool,
    /// A person started the play that runs, not an agent.
    pub person_plays: bool,
    pub(crate) starts_paused: bool,
    /// The next click on an entity in the 3D Viewport links this field to it.
    pub waiting_link: Option<LinkField>,
    /// The file clicked last in the Content Browser, while nothing outside of it was clicked since.
    pub picked_file: Option<String>,
    pub window_has_focus: bool,
    /// Where the preferences file went that could not be read.
    pub(crate) broken_preferences: Option<String>,
    /// The AI of the chat is answering, or its new code is on the way.
    pub ai_works: bool,
}

impl Desk {
    pub fn is_immersive(&self) -> bool {
        self.is_immersive
    }
}

/// The last thing that happened, for the status bar.
#[derive(Default)]
pub struct Status {
    pub text: String,
    pub is_error: bool,
}

/// An edit whose values a system may put back.
struct ComponentEdit {
    entity: Uuid,
    component: String,
    before: Option<Json>,
    after: Option<Json>,
}

#[derive(Default)]
pub struct WatchedEdits(Vec<ComponentEdit>);

pub struct EditorContext<'a> {
    pub commands: &'a mut EditorCommands,
    pub shell: &'a mut Shell,
    pub selection: &'a mut Selection,
    /// `None` while something else is open.
    pub effect: &'a mut Option<OpenEffect>,
    pub preferences: &'a mut Preferences,
    pub status: &'a mut Status,
    pub desk: &'a mut Desk,
    pub drag: &'a mut PointerDrag,
    pub viewport: &'a mut Viewport,
    pub fields: &'a mut FieldEditing,
    /// Brought back at the next start.
    pub layout: &'a mut Layout,
    /// Files that wait to be imported.
    pub(crate) imports: &'a mut FileImports,
    pub rebuild: &'a mut Rebuild,
    pub(crate) file_windows: &'a mut FileWindows,
    pub(crate) program_start: Option<&'a ProgramStart>,
    pub(crate) watched_edits: &'a mut WatchedEdits,
    pub(crate) tasks: &'a mut VecDeque<EditorTask>,
}

fn read_component(world: &World, entity: Uuid, component: &str) -> Option<Json> {
    let pool = world.pool_by_name(component)?;
    pool.read_json(
        world.entities().find_by_uuid(entity)?,
        FieldFilter::Editable,
    )
}

impl EditorContext<'_> {
    pub fn runtime(&self) -> &Runtime {
        self.commands.runtime()
    }
    pub fn runtime_mut(&mut self) -> &mut Runtime {
        self.commands.runtime_mut()
    }
    pub fn world(&self) -> &World {
        &self.commands.runtime().world
    }

    /// The floor, the lights and the camera that an open prefab or effect is shown with belong to no file.
    pub fn is_of_preview_stage(&self, entity: EntityId) -> bool {
        self.runtime().is_preview_stage_shown() && self.world().is_spawned_at_runtime(entity)
    }

    pub fn later(&mut self, task: impl FnOnce(&mut EditorContext, &mut Panels) + 'static) {
        self.tasks.push_back(Box::new(task));
    }
    pub fn open_dialog(&mut self, dialog: impl Dialog + 'static) {
        self.later(|cx, panels| panels.dialog.open(cx, Box::new(dialog), None));
    }
    /// Leaves the text field that is typed in. What the field asks for runs before the tasks added after this.
    pub fn finish_typing(&mut self) {
        let asked = self.shell.finish_typing(self.commands.runtime_mut());
        for action in asked {
            self.later(move |cx, panels| run_action(cx, panels, &action));
        }
    }

    /// Opens the window over the panels, or closes the open one.
    pub fn show_window(&mut self, window: Option<Window>) {
        self.desk.open_window = window;
        self.desk.window_offset = Vec2::ZERO;
        if window.is_some() {
            self.set_immersive(false);
            self.desk.viewport_has_focus = false;
        }
    }
    pub(crate) fn toggle_window(&mut self, window: Window) {
        let is_open = self.desk.open_window == Some(window);
        self.show_window((!is_open).then_some(window));
    }
    pub fn is_pointer_on_window(&self) -> bool {
        let window = self.desk.open_window;
        window.is_some_and(|window| self.shell.is_pointer_on(window.node()))
    }
    /// The empty parts of a window move it, so that it need not cover what is worked on.
    pub(crate) fn move_open_window(&mut self) {
        let window = self.desk.open_window;
        let is_held = window.is_some_and(|window| self.shell.is_held(window.node()));
        let pointer = self.shell.pointer().filter(|_| is_held);
        let offset = &mut self.desk.window_offset;
        if let Some(pointer) = pointer {
            let pointer = pointer / self.shell.scale();
            let grab = *self.desk.window_grab.get_or_insert(pointer - *offset);
            *offset = pointer - grab;
        } else {
            self.desk.window_grab = None;
        }
        let Vec2 { x, y } = *offset;
        let view = self.shell.view::<EditorShell>();
        view.window_left = UiLength::Px(x.round());
        view.window_top = UiLength::Px(y.round());
    }

    /// Shows only the 3D Viewport, over the whole screen.
    pub fn set_immersive(&mut self, immersive: bool) {
        if immersive == self.desk.is_immersive {
            return;
        }
        let window = self.commands.runtime_mut().platform();
        if immersive {
            self.desk.was_full_screen = window.is_window_full_screen();
            window.set_window_full_screen(true);
            self.shell.leave_pointer();
        } else {
            window.set_window_full_screen(self.desk.was_full_screen);
        }
        self.desk.is_immersive = immersive;
    }

    pub fn text(&self, key: &str) -> String {
        self.shell.text(key)
    }
    /// With the values of its {name} places.
    pub fn text_with<const N: usize>(&self, key: &str, values: [(&str, Json); N]) -> String {
        self.shell.text_with(key, values)
    }
    /// The key that runs the command, or that it has none.
    pub fn describe_key(&self, command: ShortcutCommand) -> String {
        let chord = self.preferences.keys.find_chord(command);
        chord.map_or_else(
            || self.text("editor.shortcut.no_key"),
            |chord| chord.to_string(),
        )
    }

    pub fn show_status(&mut self, text: impl Into<String>) {
        *self.status = Status {
            text: text.into(),
            is_error: false,
        };
    }
    /// The string with this key.
    pub fn say(&mut self, key: &str) {
        self.show_status(self.text(key));
    }
    pub fn say_with<const N: usize>(&mut self, key: &str, values: [(&str, Json); N]) {
        self.show_status(self.text_with(key, values));
    }
    pub fn show_error(&mut self, text: impl Into<String>) {
        let text = text.into();
        info!("Refused: {text}");
        *self.status = Status {
            text,
            is_error: true,
        };
    }
    /// After what the status bar says already.
    pub fn add_status(&mut self, text: &str) {
        self.status.text.push_str(text);
    }

    /// Runs a command as an agent does. The status bar says why one failed.
    pub fn invoke(&mut self, command: &str, params: &Json) -> Result<Json> {
        let answer = self.commands.invoke(command, params, &EditSource::Person);
        if let Err(error) = &answer {
            self.show_error(error.message.clone());
        }
        answer
    }
    /// For a caller that needs no answer. Returns whether it worked.
    pub fn run(&mut self, command: &str, params: &Json) -> bool {
        self.invoke(command, params).is_ok()
    }

    /// Everything that `edits` changes is one undo step, or part of the step of a pointer drag that goes on.
    pub fn as_one_step<T>(&mut self, edits: impl FnOnce(&mut Self) -> T) -> T {
        if self
            .commands
            .undo_stack()
            .has_open_group(&EditSource::Person)
        {
            return edits(self);
        }
        self.commands
            .begin_undo_group(&EditSource::Person, Vec::new());
        let done = edits(self);
        self.commands.end_undo_group(&EditSource::Person);
        done
    }

    /// `changed` holds the fields that the person changed.
    pub fn edit_component(&mut self, entity: Uuid, component: &str, changed: &Json) {
        let mut params = json_object! { "uuid": entity.to_string() };
        if component == Name::NAME {
            params.set("name", changed["name"].clone());
        } else {
            params.set("keep_world_transform", component == ChildOf::NAME);
            params["components"].set(component, changed.clone());
        }
        let before = read_component(self.world(), entity, component);
        self.run("entity_patch", &params);
        let after = read_component(self.world(), entity, component);
        self.watched_edits.0.push(ComponentEdit {
            entity,
            component: component.to_owned(),
            before,
            after,
        });
    }
    /// Says when a system put values of the last frame's edits back, as a camera rig does with its camera.
    pub(crate) fn report_returned_edits(&mut self) {
        for edit in std::mem::take(&mut self.watched_edits.0) {
            let is_returned = self.runtime().is_paused()
                && edit.before != edit.after
                && read_component(self.world(), edit.entity, &edit.component) == edit.before;
            if is_returned {
                self.say_with(
                    "editor.status.edit_returned",
                    [("component", edit.component.into())],
                );
            }
        }
    }

    pub fn save_tuning(&mut self, name: &str) {
        if let Ok(saved) = self.invoke("tuning_save", &json_object! { "domain": name }) {
            self.say_with("editor.status.saved", [("name", saved["path"].clone())]);
        }
    }

    /// New files go into the game's folder, or into the engine's while no game is open.
    pub fn new_file_mount(&self) -> &'static str {
        let game = self
            .runtime()
            .files()
            .resolve_mounted_write_path("game://scenes/");
        if game.is_some() { "game" } else { "engine" }
    }
}
