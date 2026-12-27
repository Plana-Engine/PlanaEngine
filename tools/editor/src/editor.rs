//! The Editor over a running engine: what it holds, and what it does in every frame.

use std::cell::{Ref, RefCell, RefMut};
use std::collections::VecDeque;
use std::path::{Path, PathBuf};
use std::rc::Rc;
use std::time::{Duration, Instant};

use log::{error, warn};
use plana_agent::{EditorCommands, FrameTool};
use plana_core::error::{ErrorCode, Result};
use plana_core::string_id::StringId;
use plana_core::uuid::Uuid;
use plana_platform::disk::path_text;
use plana_platform::input::{InputFrame, KeyCode};
use plana_runtime::runtime::{InputOwner, StartedFrame};
use plana_ui::pick_start_language;
use plana_ui::resources::UiRequestedAction;

use crate::commands::{acts_on_scene, list_action_names, press, run_action, run_command};
use crate::context::{Desk, EditorContext, EditorTask, Status, WatchedEdits};
use crate::dialogs::{FileImports, Recover, take_offered_files};
use crate::effects::OpenEffect;
use crate::fields::FieldEditing;
use crate::file_windows::FileWindows;
use crate::kept_edits;
use crate::layout::Layout;
use crate::menus::update_menus;
use crate::next_run::{CrashRelaunch, ProgramStart};
use crate::panels::{CHAT_ROWS, ChatOptions, LOG_ROWS, Panels, RunBefore};
use crate::play::PlayState;
use crate::pointer_drag::PointerDrag;
use crate::preferences::Preferences;
use crate::rebuild::{self, Rebuild, RebuildOptions};
use crate::scenes::is_in_scene_folder;
use crate::selection::Selection;
use crate::shell::{LANGUAGES, Shell};
use crate::shell_state::{show_git_checkout, update_shell};
use crate::shortcuts::{ChordRepeat, KeyChord, SHORTCUTS, ShortcutCommand};
use crate::viewport::{
    Viewport, choose_view_camera, draw_tools, mark_undrawn_entities, move_camera_by_mouse,
    outline_selected, place_viewport, update_viewport_focus, update_viewport_hint,
    update_viewport_pointer,
};

const LAYOUT_FILE: &str = "editor_layout.json";
/// Below this the dialogs do not fit.
const SMALLEST_WINDOW: (u32, u32) = (800, 600);

#[derive(Default)]
pub struct EditorOptions {
    /// Scenes open paused, to be edited.
    pub starts_paused: bool,
    /// Without one the preferences and the layout are not kept.
    pub preferences_file: Option<PathBuf>,
    /// Without them nobody answers in the AI Chat.
    pub chat: Option<ChatOptions>,
    pub run_before: RunBefore,
    /// How this program was started. Without it nothing starts the Editor again.
    pub start: Option<ProgramStart>,
    /// A crash starts the Editor again.
    pub starts_after_crash: bool,
    /// Without it nothing builds the engine from the Editor.
    pub rebuild: Option<RebuildOptions>,
}

/// Which entities were selected in which opening of a scene. A world that is made again gives them new ids.
#[derive(Default)]
struct KeptSelection {
    uuids: Vec<Uuid>,
    scene_generation: u64,
    opening: u64,
}

/// Slows the frames down while nobody uses the Editor, so that it leaves the machine to others.
struct Rest {
    used_at: Instant,
    commands_run: u64,
}

impl Rest {
    fn update(&mut self, now: Instant, is_used: bool, commands_run: u64) {
        const AFTER: Duration = Duration::from_secs(10);
        const PAUSE: Duration = Duration::from_millis(50);
        if is_used || std::mem::replace(&mut self.commands_run, commands_run) != commands_run {
            self.used_at = now;
        }
        if now - self.used_at > AFTER {
            std::thread::sleep(PAUSE);
        }
    }
}

pub struct Editor {
    shell: Shell,
    panels: Panels,
    selection: Selection,
    effect: Option<OpenEffect>,
    preferences: Preferences,
    status: Status,
    desk: Desk,
    drag: PointerDrag,
    viewport: Viewport,
    fields: FieldEditing,
    imports: FileImports,
    rebuild: Rebuild,
    crash_relaunch: Option<CrashRelaunch>,
    file_windows: FileWindows,
    watched_edits: WatchedEdits,
    tasks: VecDeque<EditorTask>,
    layout: Layout,

    options: EditorOptions,
    written_layout: Layout,
    written_preferences: Preferences,
    next_look_sec: f64,
    kept_selection: KeptSelection,
    /// How many edits the scene had when its reflections were last captured again.
    edits_in_reflections: u64,
    shortcut_repeats: Vec<ChordRepeat>,
    /// It was open when the frame's keys came, so they are for it.
    rest: Rest,
}

impl Editor {
    fn new(commands: &EditorCommands, mut options: EditorOptions) -> Result<Self> {
        let mut panels = Panels::default();
        let own_names = list_action_names().into_iter().map(StringId::new);
        let mut names: Vec<_> = own_names.collect();
        for panel in panels.all() {
            names.extend(panel.action_names());
        }
        let mut desk = Desk::default();
        desk.starts_paused = options.starts_paused;
        Ok(Self {
            shell: Shell::new(commands.runtime(), Panels::SCREENS, names)?,
            panels,
            selection: Selection::default(),
            effect: None,
            preferences: Preferences::default(),
            status: Status::default(),
            desk,
            drag: PointerDrag::default(),
            viewport: Viewport::default(),
            fields: FieldEditing::default(),
            imports: FileImports::default(),
            rebuild: Rebuild::new(options.rebuild.take(), options.start.as_ref()),
            crash_relaunch: None,
            file_windows: FileWindows::new(
                options.start.as_ref().map(|start| start.program.clone()),
            ),
            watched_edits: WatchedEdits::default(),
            tasks: VecDeque::new(),
            layout: Layout::default(),
            options,
            written_layout: Layout::default(),
            written_preferences: Preferences::default(),
            next_look_sec: 0.0,
            kept_selection: KeptSelection::default(),
            edits_in_reflections: 0,
            shortcut_repeats: vec![ChordRepeat::default(); SHORTCUTS.len()],
            rest: Rest {
                used_at: Instant::now(),
                commands_run: 0,
            },
        })
    }

    pub fn shell(&self) -> &Shell {
        &self.shell
    }
    pub fn shell_mut(&mut self) -> &mut Shell {
        &mut self.shell
    }
    pub fn selection(&self) -> &Selection {
        &self.selection
    }
    pub fn desk(&self) -> &Desk {
        &self.desk
    }
    pub fn status(&self) -> &Status {
        &self.status
    }
    pub fn preferences(&self) -> &Preferences {
        &self.preferences
    }

    /// Everything that a panel works with, and the panels.
    fn split<'a>(
        &'a mut self,
        commands: &'a mut EditorCommands,
    ) -> (EditorContext<'a>, &'a mut Panels) {
        let cx = EditorContext {
            commands,
            shell: &mut self.shell,
            selection: &mut self.selection,
            effect: &mut self.effect,
            preferences: &mut self.preferences,
            status: &mut self.status,
            desk: &mut self.desk,
            drag: &mut self.drag,
            viewport: &mut self.viewport,
            fields: &mut self.fields,
            layout: &mut self.layout,
            imports: &mut self.imports,
            rebuild: &mut self.rebuild,
            file_windows: &mut self.file_windows,
            program_start: self.options.start.as_ref(),
            watched_edits: &mut self.watched_edits,
            tasks: &mut self.tasks,
        };
        (cx, &mut self.panels)
    }

    /// Does something as a button or a key of the Editor does.
    pub fn act<T>(
        &mut self,
        commands: &mut EditorCommands,
        work: impl FnOnce(&mut EditorContext, &mut Panels) -> T,
    ) -> T {
        let (mut cx, panels) = self.split(commands);
        let done = work(&mut cx, panels);
        while let Some(task) = cx.tasks.pop_front() {
            task(&mut cx, panels);
        }
        done
    }
    pub fn run_command(&mut self, commands: &mut EditorCommands, command: ShortcutCommand) {
        self.act(commands, |cx, panels| run_command(cx, panels, command));
    }

    fn start(&mut self, commands: &mut EditorCommands) {
        commands.runtime_mut().platform().set_confirm_on_close(true);
        commands
            .runtime_mut()
            .platform()
            .set_full_screen_key_enabled(false);
        commands.set_person_present(true);
        self.read_preferences(commands);
        self.restore_layout(commands);
        let chat = self.options.chat.take();
        let run_before = self.options.run_before;
        self.act(commands, |cx, panels| {
            if let Some(chat) = chat {
                panels.ai_chat.open(cx, chat, run_before);
            }
            cx.pause_new_scene();
            cx.show_guides();
        });
        self.crash_relaunch = self.make_crash_relaunch(run_before);
    }
    fn make_crash_relaunch(&self, run_before: RunBefore) -> Option<CrashRelaunch> {
        let start = self.options.start.clone();
        let start = start.filter(|_| self.options.starts_after_crash)?;
        let folder = self.panels.ai_chat.folder()?.path().to_owned();
        let is_after_crash = run_before.crashed_process.is_some();
        Some(CrashRelaunch::new(
            start,
            folder,
            is_after_crash,
            Instant::now(),
        ))
    }

    fn stop(&mut self, commands: &mut EditorCommands) {
        self.crash_relaunch = None;
        self.act(commands, |cx, panels| {
            panels.ai_chat.close(cx);
            cx.end_pointer_drag();
            cx.set_immersive(false);
        });
        self.remember_layout(commands);
        commands.set_person_present(false);
        commands.kept_edits_mut().close();
        let runtime = commands.runtime_mut();
        runtime.platform().set_confirm_on_close(false);
        runtime.platform().set_full_screen_key_enabled(true);
        runtime.set_input_owner(InputOwner::Game);
        runtime.viewer_camera_mut().enabled = false;
        runtime.outline_entities(&[]);
        runtime.hide_tools();
        runtime.set_game_view_area(Some(plana_runtime::runtime::GameViewArea::default()));
        runtime.set_paused(false);
    }

    /// Another Editor may have changed them, so they are read again when the person comes back to this one.
    fn read_preferences(&mut self, commands: &mut EditorCommands) {
        let mut broken_file = None;
        if let Some(file) = &self.options.preferences_file {
            match Preferences::read(file) {
                Ok(preferences) => self.preferences = preferences,
                Err(error) => {
                    warn!("Editor preferences are not read: {}", error.message);
                    if error.code == ErrorCode::InvalidData {
                        broken_file = set_aside(file).map(|aside| path_text(&aside));
                    }
                }
            }
        }
        self.written_preferences = self.preferences.clone();
        self.show_language(commands);
        if let Some(file) = broken_file {
            self.desk.broken_preferences = Some(file.clone());
            self.act(commands, |cx, _| {
                cx.say_with("editor.preferences.broken_file", [("path", file.into())]);
            });
        }
    }
    /// The person's own one, or the system's.
    fn show_language(&mut self, commands: &mut EditorCommands) {
        let of_system = commands.runtime_mut().platform().preferred_languages();
        let known: Vec<_> = LANGUAGES
            .iter()
            .map(|(code, _)| (*code).to_owned())
            .collect();
        let chosen = self.preferences.language.as_deref();
        let (language, _) = pick_start_language(chosen, &of_system, &known, LANGUAGES[0].0);
        if language != self.shell.language()
            && let Err(error) = self.shell.set_language(language)
        {
            warn!("The Editor's language: {}", error.message);
        }
    }
    fn write_preferences(&mut self, commands: &mut EditorCommands) {
        if self.preferences == self.written_preferences {
            return;
        }
        self.written_preferences = self.preferences.clone();
        self.show_language(commands);
        let file = self.options.preferences_file.as_ref();
        if let Some(Err(error)) = file.map(|file| self.preferences.write(file)) {
            self.act(commands, |cx, _| {
                let reason = [("reason", error.message.into())];
                cx.show_error(cx.text_with("editor.preferences.not_saved", reason));
            });
        }
    }

    fn layout_file(&self) -> Option<PathBuf> {
        let preferences = self.options.preferences_file.as_ref()?;
        Some(preferences.with_file_name(LAYOUT_FILE))
    }
    fn restore_layout(&mut self, commands: &mut EditorCommands) {
        if let Some(file) = self.layout_file() {
            self.layout = Layout::read(&file);
            self.written_layout = self.layout.clone();
        }
        self.shell.restore_layout(&self.layout);
        let window = commands.runtime_mut().platform();
        window.set_smallest_window_size(SMALLEST_WINDOW.0, SMALLEST_WINDOW.1);
        // The window that is there also has to be as large as the smallest one.
        let placement = self.layout.window.or_else(|| window.window_placement());
        if let Some(placement) = placement {
            window.set_window_placement(placement);
        }
    }
    fn remember_layout(&mut self, commands: &mut EditorCommands) {
        let Some(file) = self.layout_file() else {
            return;
        };
        self.shell.remember_layout(&mut self.layout);
        let runtime = commands.runtime_mut();
        if let Some(placement) = runtime.platform().window_placement() {
            self.layout.window = Some(placement);
        }
        let game = runtime.game_name().unwrap_or_default().to_owned();
        let scene = runtime.scene_path().filter(|path| is_in_scene_folder(path));
        let scene = scene.map(str::to_owned);
        if let Some(scene) = &scene {
            self.layout.add_recent_scene(&game, scene);
        }
        if self.layout == self.written_layout {
            return;
        }
        // Other Editors write the scenes of their games into it too.
        self.layout.recent_scenes = Layout::read(&file).recent_scenes;
        if let Some(scene) = &scene {
            self.layout.add_recent_scene(&game, scene);
        }
        if let Err(error) = self.layout.write(&file) {
            warn!("Editor layout is not saved: {}", error.message);
        }
        self.written_layout = self.layout.clone();
    }

    fn keep_selection_of_reloaded_scene(&mut self, commands: &mut EditorCommands) {
        let runtime = commands.runtime();
        let kept = &mut self.kept_selection;
        let generation = runtime.scene_generation();
        let is_reloaded =
            generation != kept.scene_generation && runtime.scene_edits().opening == kept.opening;
        if is_reloaded {
            kept.scene_generation = generation;
            let uuids = std::mem::take(&mut kept.uuids);
            self.act(commands, |cx, _| cx.select_uuids(&uuids));
        }
        self.selection.forget_dead(&commands.runtime().world);
    }
    fn remember_selection(&mut self, commands: &EditorCommands) {
        let runtime = commands.runtime();
        let entities = runtime.world.entities();
        let selected = self.selection.all().iter();
        self.kept_selection = KeptSelection {
            uuids: selected
                .filter_map(|entity| entities.uuid(*entity))
                .collect(),
            scene_generation: runtime.scene_generation(),
            opening: runtime.scene_edits().opening,
        };
    }

    fn prepare_for_crash(&mut self, commands: &mut EditorCommands) {
        if let Some(folder) = self.panels.ai_chat.folder() {
            kept_edits::follow_open_file(commands, folder.path());
        }
        let now = Instant::now();
        commands.keep_unsaved_edits(now);
        if let Some(relaunch) = &mut self.crash_relaunch {
            relaunch.update(commands.runtime().scene_path(), now);
        }
    }

    /// The keys that work without a shortcut: Escape goes back one step.
    fn take_plain_keys(&mut self, commands: &mut EditorCommands, frame: &StartedFrame) {
        let input = &frame.devices;
        let is_escape = KeyChord::new(KeyCode::Escape).was_pressed(input);
        let takes_drag_back =
            input.was_key_pressed(KeyCode::Escape) || input.was_key_pressed(KeyCode::MouseRight);
        let (mut cx, panels) = self.split(commands);
        if cx.drag.is_going() {
            if takes_drag_back {
                cx.take_back_edit(ShortcutCommand::Undo);
            }
        } else if panels.dialog.is_open() {
            panels.dialog.take_keys(&mut cx, input, frame.delta_sec());
        } else if is_escape && cx.desk.waiting_link.take().is_some() {
            // Only the picking ends.
        } else if panels.preferences.is_waiting_for_key()
            || panels.project_settings.is_waiting_for_key()
        {
            // The key is for the window.
        } else if is_escape && !cx.game_has_input() && cx.shell.typed_field().is_none() {
            if cx.desk.open_window.is_some() {
                cx.later(|cx, panels| run_action(cx, panels, &press("editor.window_close")));
            } else if !cx.desk.is_immersive() {
                cx.later(|cx, panels| run_action(cx, panels, &press("editor.deselect")));
            }
        }
    }

    fn before_ticks(&mut self, commands: &mut EditorCommands, frame: &StartedFrame) {
        self.act(commands, |cx, panels| {
            rebuild::update(cx, &mut panels.ai_chat);
        });
        self.keep_selection_of_reloaded_scene(commands);
        // An edit that makes a tick crash is kept already.
        self.prepare_for_crash(commands);
        let input = &frame.devices;
        self.desk.was_menu_open = self.shell.is_menu_open();
        if !self.desk.was_menu_open {
            self.take_plain_keys(commands, frame);
        }

        self.shell.follow_pointer(commands.runtime_mut(), input);
        if !self.desk.is_immersive() {
            let asked = self.shell.handle_input(commands.runtime_mut(), input);
            self.tasks.extend(asked.into_iter().map(run_later));
        }
        self.desk.is_pointer_down = input.is_key_down(KeyCode::MouseLeft);
        let is_left_pressed = input.was_key_pressed(KeyCode::MouseLeft);
        if is_left_pressed || input.was_key_pressed(KeyCode::MouseRight) {
            self.desk.keys_at_press = input.keys.down;
        }
        if is_left_pressed {
            self.desk.was_pressed_on_outliner = self.shell.is_pointer_on("page_outliner");
            if !self.shell.is_pointer_on("page_content_browser") {
                self.desk.picked_file = None;
            }
        }

        let was_menu_open = self.desk.was_menu_open;
        let (mut cx, panels) = self.split(commands);
        let walks_rows = cx.desk.was_pressed_on_outliner
            && cx.effect.is_none()
            && !was_menu_open
            && !panels.dialog.is_open()
            && !cx.game_has_input()
            && cx.desk.open_window.is_none()
            && cx.shell.typed_field().is_none();
        if walks_rows {
            panels.outliner.walk_rows(&mut cx, input, frame.delta_sec());
        }
        let is_timeline_free =
            !was_menu_open && !panels.dialog.is_open() && !cx.is_pointer_on_window();
        if is_timeline_free && cx.shell.is_pointer_on("page_timeline") {
            panels.timeline.scroll_by(input.scroll_delta);
        }
        choose_view_camera(&mut cx, panels);
        update_viewport_focus(&mut cx, panels, input);
        move_camera_by_mouse(&mut cx, panels, input);
        update_viewport_pointer(&mut cx, panels, input);
        mark_undrawn_entities(&mut cx);

        // A chord that the Editor takes from the game must not reach it too.
        let game_has_input = cx.game_has_input();
        let mut shortcuts = SHORTCUTS.iter().enumerate();
        let is_chord_held = shortcuts.any(|(place, shortcut)| {
            let is_taken = shortcut.works_in_game
                || (!game_has_input && shortcut.command == ShortcutCommand::SaveScene);
            let chord = cx.preferences.keys.chord(place).filter(|_| is_taken);
            chord.is_some_and(|chord| chord.is_held(input))
        });
        let is_held_back = !cx.desk.viewport_has_focus
            || cx.shell.typed_field().is_some()
            || panels.dialog.is_open()
            || is_chord_held;
        cx.runtime_mut().set_input_owner(if is_held_back {
            InputOwner::Tools
        } else if game_has_input {
            InputOwner::GameInEditor
        } else {
            InputOwner::Game
        });
    }

    fn run_shortcuts(&mut self, commands: &mut EditorCommands, frame: &StartedFrame) {
        let input: &InputFrame = &frame.devices;
        let typed = self.shell.typed_field();
        let is_menu_open = self.desk.was_menu_open;
        let game_has_input = self.split(commands).0.game_has_input();
        // While the right mouse button flies the camera, the keys that move it are no shortcuts.
        let is_flying = !game_has_input && input.is_key_down(KeyCode::MouseRight);
        let (mut cx, panels) = self.split(commands);
        let is_left = cx.desk.viewport_has_focus || typed.is_some() || panels.dialog.is_open();
        if panels.preferences.take_key(&mut cx, input, is_left)
            || panels.project_settings.take_key(&mut cx, input, is_left)
        {
            return;
        }
        for (place, shortcut) in SHORTCUTS.iter().enumerate() {
            let Some(chord) = self.preferences.keys.chord(place) else {
                continue;
            };
            let has_fired = if shortcut.repeats {
                self.shortcut_repeats[place].fires(input, chord, frame.delta_sec())
            } else {
                chord.was_pressed(input)
            };
            let is_behind_window =
                self.desk.open_window.is_some() && acts_on_scene(shortcut.command);
            let is_allowed = !is_menu_open
                && !typed.is_some_and(|field| chord.is_for_text_field(field))
                && !is_behind_window
                && (!self.panels.dialog.is_open() || shortcut.works_in_dialog)
                && (!game_has_input || shortcut.works_in_game)
                && !(is_flying && chord.is_plain());
            if has_fired && is_allowed {
                self.run_command(commands, shortcut.command);
            }
        }
    }

    fn before_shown(&mut self, commands: &mut EditorCommands, frame: &StartedFrame) {
        let had_focus = std::mem::replace(
            &mut self.desk.window_has_focus,
            commands.runtime_mut().platform().has_window_focus(),
        );
        self.desk.now_sec += frame.delta_sec();
        self.keep_selection_of_reloaded_scene(commands);
        if self.desk.window_has_focus && !had_focus {
            self.read_preferences(commands);
        }
        let is_after_crash = self.options.run_before.crashed_process.take().is_some();
        self.act(commands, |cx, panels| {
            cx.report_returned_edits();
            ask_about_leftover_edits(cx, panels, is_after_crash);
            report_reload(cx);
            cx.report_ended_recording();
            cx.update_file_windows();
            if cx.runtime_mut().platform().take_close_request() {
                cx.ask_to_quit();
            }
        });
        // `act` ran what the panels asked for before the ticks.
        if !frame.devices.is_key_down(KeyCode::MouseLeft) {
            self.act(commands, |cx, panels| {
                cx.end_pointer_drag();
                panels.timeline.end_drag();
            });
            let runtime = commands.runtime_mut();
            let edits = runtime.scene_edits().record_count();
            if std::mem::replace(&mut self.edits_in_reflections, edits) != edits {
                runtime.recapture_reflections();
            }
        }
        self.run_shortcuts(commands, frame);
        self.write_preferences(commands);
        // A button or a key may have ended the play just now.
        self.keep_selection_of_reloaded_scene(commands);
        self.remember_selection(commands);

        let looks = self.desk.now_sec >= self.next_look_sec;
        if looks {
            self.next_look_sec = self.desk.now_sec + 1.0;
            self.remember_layout(commands);
        }
        self.act(commands, |cx, panels| {
            cx.read_open_effect();
            for panel in panels.all() {
                panel.update_view(cx);
            }
            // The AI Chat takes those that were dropped on it.
            take_offered_files(cx, panels);
            choose_view_camera(cx, panels);
            outline_selected(cx);
            update_viewport_hint(cx);
            if looks {
                show_git_checkout(cx);
            }
            update_menus(cx);
            update_shell(cx);
        });
        let follows_log = self.shell.is_scrolled_to_end(LOG_ROWS);
        let follows_chat = self.panels.ai_chat.take_follows_end(&self.shell);
        self.shell.update(commands.runtime(), frame.delta_sec());
        if follows_log {
            self.shell.scroll_to_end(LOG_ROWS);
        }
        if follows_chat {
            self.shell.scroll_to_end(CHAT_ROWS);
        }
        let (mut cx, panels) = self.split(commands);
        place_viewport(&mut cx);
        let drawn = draw_tools(&mut cx, panels);
        let shown = commands.runtime_mut().show_tools(self.shell.ui(), drawn);
        if let Err(problem) = shown {
            error!("Editor: {}", problem.message);
        }
        let now = Instant::now();
        self.prepare_for_crash(commands);
        let has_window = commands.runtime().config().has_window();
        let is_used = !has_window
            || self.desk.window_has_focus
            || PlayState::of(commands.runtime()) == PlayState::Playing
            || self.desk.ai_works
            || commands.is_recording();
        self.rest.update(now, is_used, commands.commands_run());
    }
}

/// The next save writes a new file, and what is in the broken one is not lost.
fn set_aside(broken: &Path) -> Option<PathBuf> {
    let mut aside = broken.as_os_str().to_owned();
    aside.push(".broken");
    let aside = PathBuf::from(aside);
    std::fs::rename(broken, &aside).ok()?;
    Some(aside)
}

fn run_later(asked: UiRequestedAction) -> EditorTask {
    Box::new(move |cx, panels| run_action(cx, panels, &asked))
}

fn ask_about_leftover_edits(cx: &mut EditorContext, panels: &Panels, is_after_crash: bool) {
    if is_after_crash {
        cx.say("editor.status.crashed");
        if cx.commands.kept_edits().leftover().is_some() {
            let crashed = std::mem::take(&mut cx.status.text);
            if let Err(error) = cx.recover_leftover_edits() {
                cx.show_error(error.message);
            }
            cx.status.text = format!("{crashed}. {}", cx.status.text);
        }
    }
    if let Some(file) = cx.commands.kept_edits_mut().take_unreadable() {
        let path = [("path", path_text(&file).into())];
        cx.show_error(cx.text_with("editor.status.unreadable_edits", path));
    }
    if cx.commands.kept_edits().leftover().is_some() && !panels.dialog.is_open() {
        cx.open_dialog(Recover);
    }
}

fn report_reload(cx: &mut EditorContext) {
    let Some(count) = cx.runtime_mut().take_full_reload_count() else {
        return;
    };
    let problems = cx.runtime().file_problems().len();
    let text = if problems == 0 {
        "editor.status.reloaded"
    } else {
        "editor.status.reloaded_problems"
    };
    cx.say_with(
        text,
        [("count", count.into()), ("problems", problems.into())],
    );
}

/// The Editor of a running engine, which works in every frame.
#[derive(Clone)]
pub struct RunningEditor(Rc<RefCell<Editor>>);

impl RunningEditor {
    pub fn start(commands: &mut EditorCommands, options: EditorOptions) -> Result<Self> {
        let mut editor = Editor::new(commands, options)?;
        editor.start(commands);
        let running = Self(Rc::new(RefCell::new(editor)));
        commands.set_frame_tool(Some(Box::new(running.clone())));
        Ok(running)
    }
    /// The engine runs on without it.
    pub fn stop(self, commands: &mut EditorCommands) {
        commands.set_frame_tool(None);
        self.0.borrow_mut().stop(commands);
    }

    /// Between frames.
    pub fn borrow(&self) -> Ref<'_, Editor> {
        self.0.borrow()
    }
    pub fn borrow_mut(&self) -> RefMut<'_, Editor> {
        self.0.borrow_mut()
    }
}

impl FrameTool for RunningEditor {
    fn before_ticks(&mut self, commands: &mut EditorCommands, frame: &StartedFrame) {
        self.0.borrow_mut().before_ticks(commands, frame);
    }
    fn before_shown(&mut self, commands: &mut EditorCommands, frame: &StartedFrame) {
        self.0.borrow_mut().before_shown(commands, frame);
    }
    fn show_screenshot_outcome(&mut self, commands: &mut EditorCommands, outcome: Result<String>) {
        let mut editor = self.0.borrow_mut();
        editor.act(commands, |cx, _| match outcome {
            Ok(text) => cx.show_status(text),
            Err(error) => cx.show_error(error.message),
        });
    }
}
