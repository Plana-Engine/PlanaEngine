//! The Editor Preferences window: the language, the idle time of agents' engines and the key of every shortcut.

use plana_core::NamedEnum as _;
use plana_core::string_id::StringId;
use plana_core::ui_control::UiControlValue;
use plana_platform::input::{InputFrame, KeyCode};
use plana_ui::resources::UiRequestedAction;
use plana_world::{Reflect, Resource};

use crate::context::{EditorContext, Window};
use crate::fields::{EditorFieldItem, parse_number, row_file};
use crate::keymap::{Keymap, RefusedKey};
use crate::panel::{Panel, PanelAction};
use crate::shell::LANGUAGES;
use crate::shortcuts::{KeyChord, SHORTCUTS, ShortcutGroup, was_unusable_key_pressed};

/// A day; whoever wants longer types 0.
const MOST_IDLE_MINUTES: u32 = 1440;

/// One line of the key list in Editor Preferences: a shortcut with its key button, or a group heading (Template)
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct EditorKeyItem {
    pub template: String,
    pub action: String,
    pub keys: String,
    #[field(default = StringId::new("editor_body"))]
    pub keys_style: StringId,
    /// It has another key than it starts with, so its Reset button shows
    pub changed: bool,
    /// Its key can be removed
    pub can_clear: bool,
}

/// What the Editor Preferences window shows
#[derive(Clone, Debug, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
pub struct EditorPreferences {
    pub shown: bool,
    pub preference_rows: Vec<EditorFieldItem>,
    pub key_rows: Vec<EditorKeyItem>,
    pub note: String,
}

#[derive(Default)]
pub struct PreferencesWindow {
    search: String,
    /// The shortcut that takes the next key.
    waiting: Option<usize>,
    /// A second click on Reset All brings them back.
    keys_before_reset: Option<Keymap>,
    note: String,
    /// The shortcut of each row of the list; none for a heading.
    shown_shortcuts: Vec<Option<usize>>,
}

fn group_heading(group: ShortcutGroup) -> &'static str {
    match group {
        ShortcutGroup::General => "editor.shortcut_group.general",
        ShortcutGroup::Edit => "editor.shortcut_group.edit",
        ShortcutGroup::Play => "editor.shortcut_group.play",
        ShortcutGroup::View => "editor.shortcut_group.view",
    }
}

/// The options are `LANGUAGES` in their order.
fn describe_language(cx: &EditorContext) -> EditorFieldItem {
    let current = cx.shell.language();
    let selected = LANGUAGES.iter().position(|(code, _)| *code == current);
    let selected = selected.unwrap_or(0);
    EditorFieldItem {
        template: row_file("enum"),
        label: cx.text("editor.preferences.language"),
        tip: cx.text("editor.preferences.language_tip"),
        value: LANGUAGES[selected].1.to_owned(),
        options: LANGUAGES.map(|(_, name)| name.to_owned()).into(),
        selected: selected as u32,
        ..EditorFieldItem::default()
    }
}

fn describe_idle_time(cx: &EditorContext) -> EditorFieldItem {
    let minutes = cx.preferences.idle_engine_exit_minutes.unwrap_or(0);
    EditorFieldItem {
        label: cx.text("editor.preferences.idle_engine_exit"),
        tip: cx.text("editor.preferences.idle_engine_exit_tip"),
        value: minutes.to_string(),
        ..EditorFieldItem::default()
    }
}

/// `None` for a text that is no whole number of minutes in the limits.
fn read_idle_minutes(text: &str) -> Option<u32> {
    let minutes = parse_number(text)?;
    let is_taken =
        minutes.fract() == 0.0 && (0.0..=f64::from(MOST_IDLE_MINUTES)).contains(&minutes);
    is_taken.then_some(minutes as u32)
}

impl PreferencesWindow {
    pub(crate) fn is_waiting_for_key(&self) -> bool {
        self.waiting.is_some()
    }

    /// Gives the pressed key to the shortcut that waits for one, and returns whether the frame's keys are for that.
    pub(crate) fn take_key(
        &mut self,
        cx: &mut EditorContext,
        input: &InputFrame,
        is_left: bool,
    ) -> bool {
        let is_left = is_left || cx.desk.open_window != Some(Window::Preferences);
        let Some(row) = self.waiting.filter(|_| !is_left) else {
            self.waiting = None;
            return false;
        };
        if let Some(pressed) = KeyChord::find_pressed(input) {
            self.waiting = None;
            self.note.clear();
            // Escape alone cancels; it can be nobody's key.
            if pressed != KeyChord::new(KeyCode::Escape) {
                self.change_key(cx, row, Some(pressed));
            }
        } else if was_unusable_key_pressed(input) {
            self.note = cx.text("editor.preferences.key_unusable");
        }
        true
    }

    fn change_key(&mut self, cx: &mut EditorContext, row: usize, chord: Option<KeyChord>) {
        self.keys_before_reset = None;
        let changed = cx.preferences.keys.set_chord(row, chord);
        self.show_change(cx, row, chord, changed);
    }
    fn show_change(
        &mut self,
        cx: &EditorContext,
        row: usize,
        chord: Option<KeyChord>,
        changed: Result<Option<usize>, RefusedKey>,
    ) {
        let (text, other) = match changed {
            Ok(None) => {
                self.note.clear();
                return;
            }
            Ok(Some(lost)) => ("editor.preferences.key_taken", lost),
            Err(refused) => (refused.reason, refused.kept_by.unwrap_or(row)),
        };
        let keys = chord.map_or_else(String::new, |chord| chord.to_string());
        let action = cx.text(&SHORTCUTS[other].action_key());
        self.note = cx.text_with(text, [("keys", keys.into()), ("action", action.into())]);
    }

    fn reset_all(&mut self, cx: &mut EditorContext) {
        self.waiting = None;
        let keys = &mut cx.preferences.keys;
        let said = if let Some(before) = self.keys_before_reset.take() {
            *keys = before;
            "editor.preferences.keys_restored"
        } else {
            self.keys_before_reset = Some(std::mem::take(keys));
            "editor.preferences.keys_reset"
        };
        self.note = cx.text(said);
    }

    fn find_shortcut(&self, asked: &UiRequestedAction) -> Option<usize> {
        *self.shown_shortcuts.get(asked.item()?)?
    }

    fn describe_shortcut(&self, cx: &EditorContext, row: usize) -> EditorKeyItem {
        let chord = cx.preferences.keys.chord(row);
        let is_changed = cx.preferences.keys.is_changed(row);
        let is_waiting = self.waiting == Some(row);
        EditorKeyItem {
            action: cx.text(&SHORTCUTS[row].action_key()),
            keys: match chord {
                _ if is_waiting => cx.text("editor.preferences.press_key"),
                Some(chord) => chord.to_string(),
                None => "-".to_owned(),
            },
            keys_style: StringId::new(if is_waiting {
                "editor_question"
            } else if is_changed {
                "editor_heading"
            } else {
                "editor_body"
            }),
            changed: is_changed,
            can_clear: !SHORTCUTS[row].is_required && chord.is_some(),
            ..EditorKeyItem::default()
        }
    }

    fn list_keys(&mut self, cx: &EditorContext) -> Vec<EditorKeyItem> {
        let search = self.search.to_ascii_lowercase();
        let is_found = |text: &str| text.to_ascii_lowercase().contains(&search);
        let mut rows = Vec::new();
        self.shown_shortcuts.clear();
        for (_, group) in ShortcutGroup::ALL {
            let of_group = (0..SHORTCUTS.len()).filter(|row| SHORTCUTS[*row].group == *group);
            let found: Vec<_> = of_group
                .filter(|row| {
                    let chord = cx.preferences.keys.chord(*row);
                    is_found(&cx.text(&SHORTCUTS[*row].action_key()))
                        || chord.is_some_and(|chord| is_found(&chord.to_string()))
                })
                .collect();
            if found.is_empty() {
                continue;
            }
            rows.push(EditorKeyItem {
                template: "engine://editor/ui/key_rows/heading.ui.json".to_owned(),
                action: cx.text(group_heading(*group)),
                ..EditorKeyItem::default()
            });
            self.shown_shortcuts.push(None);
            for row in found {
                rows.push(self.describe_shortcut(cx, row));
                self.shown_shortcuts.push(Some(row));
            }
        }
        rows
    }
}

impl Panel for PreferencesWindow {
    const SCREEN: &'static str = "engine://editor/ui/panels/preferences.ui.json";
    const PARENT: &'static str = "root";
    type View = EditorPreferences;
    const ACTIONS: &'static [(&'static str, PanelAction<Self>)] = &[
        ("editor.preferences_search", |window, _, asked| {
            window.search.clone_from(&asked.text);
        }),
        ("editor.key_reset_all", |window, cx, _| window.reset_all(cx)),
        ("editor.key_change", |window, cx, asked| {
            let Some(row) = window.find_shortcut(asked) else {
                return;
            };
            // A second click on the waiting button gives up.
            window.note.clear();
            window.waiting = (window.waiting != Some(row)).then_some(row);
            if window.waiting.is_some() {
                window.note = cx.text("editor.preferences.press_new_key");
            }
        }),
        ("editor.key_clear", |window, cx, asked| {
            window.waiting = None;
            if let Some(row) = window.find_shortcut(asked) {
                window.change_key(cx, row, None);
            }
        }),
        ("editor.key_reset", |window, cx, asked| {
            window.waiting = None;
            window.keys_before_reset = None;
            if let Some(row) = window.find_shortcut(asked) {
                let changed = cx.preferences.keys.reset_chord(row);
                window.show_change(cx, row, Some(SHORTCUTS[row].first_chord), changed);
            }
        }),
    ];
    const FIELD_LIST: Option<&'static str> = Some("preference_rows");

    fn run_row_action(&mut self, cx: &mut EditorContext, asked: &UiRequestedAction) {
        if let UiControlValue::Option(option) = asked.value {
            if let Some((code, _)) = LANGUAGES.get(option as usize) {
                cx.preferences.language = Some((*code).to_owned());
                self.note.clear();
            }
        } else if asked.action.text() == "editor.field_text" && asked.value.ends_text_edit() {
            if let Some(minutes) = read_idle_minutes(&asked.text) {
                cx.preferences.idle_engine_exit_minutes =
                    Some(minutes).filter(|minutes| *minutes > 0);
                self.note.clear();
            } else {
                self.note = cx.text_with(
                    "editor.preferences.idle_engine_exit_refused",
                    [("maximum", MOST_IDLE_MINUTES.into())],
                );
            }
        }
    }

    fn update(&mut self, cx: &mut EditorContext) {
        if cx.desk.open_window != Some(Window::Preferences) {
            *self = Self {
                search: std::mem::take(&mut self.search),
                ..Self::default()
            };
            *cx.shell.view() = EditorPreferences::default();
            return;
        }
        let broken_file = cx.desk.broken_preferences.as_deref();
        let note = if self.note.is_empty()
            && let Some(path) = broken_file
        {
            cx.text_with("editor.preferences.broken_file", [("path", path.into())])
        } else {
            self.note.clone()
        };
        let key_rows = self.list_keys(cx);
        *cx.shell.view() = EditorPreferences {
            shown: true,
            preference_rows: vec![describe_language(cx), describe_idle_time(cx)],
            key_rows,
            note,
        };
    }
}
