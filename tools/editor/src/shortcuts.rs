//! The one list of the Editor's keys: every key is a row of `SHORTCUTS`, never a check of its own.

#![allow(
    clippy::enum_glob_use,
    reason = "the table is read more easily with bare names"
)]

use plana_core::NamedEnum;
use plana_platform::input::KeyCode::{self, *};
use plana_platform::input::{InputFrame, KeySet};
use plana_platform::platform::read_key_label;

use ShortcutCommand::*;
use ShortcutGroup::{Edit, General, Play, View};

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct KeyChord {
    pub key: KeyCode,
    pub ctrl: bool,
    pub shift: bool,
    pub alt: bool,
}

/// The character people look for on the keyboard, for keys whose code is a word.
const KEY_CHARACTERS: [(KeyCode, &str); 11] = [
    (Slash, "/"),
    (Minus, "-"),
    (Equals, "="),
    (Comma, ","),
    (Period, "."),
    (Semicolon, ";"),
    (Apostrophe, "'"),
    (Grave, "`"),
    (LeftBracket, "["),
    (RightBracket, "]"),
    (Backslash, "\\"),
];

/// "S" and "4" instead of "KeyS" and "Digit4".
fn key_label(key: KeyCode) -> &'static str {
    if let Some((_, character)) = KEY_CHARACTERS.iter().find(|(code, _)| *code == key) {
        return character;
    }
    let name = key.name();
    ["Key", "Digit"]
        .iter()
        .find_map(|word| name.strip_prefix(word).filter(|rest| rest.len() == 1))
        .unwrap_or(name)
}

/// Modifiers only go before the key, and mouse and gamepad are no shortcuts.
fn can_end_chord(key: KeyCode) -> bool {
    !key.is_modifier() && !key.is_mouse() && !key.is_gamepad() && key != CapsLock
}

fn keys_at_press(input: &InputFrame) -> KeySet {
    input.down_at_press.unwrap_or(input.keys.down)
}

impl KeyChord {
    pub const fn new(key: KeyCode) -> Self {
        Self {
            key,
            ctrl: false,
            shift: false,
            alt: false,
        }
    }
    pub const fn ctrl(self) -> Self {
        Self { ctrl: true, ..self }
    }
    pub const fn shift(self) -> Self {
        Self {
            shift: true,
            ..self
        }
    }
    pub const fn alt(self) -> Self {
        Self { alt: true, ..self }
    }

    fn with_modifiers_of(key: KeyCode, down: KeySet) -> Self {
        let is_down = |left, right| down.contains(left) || down.contains(right);
        Self {
            key,
            ctrl: is_down(LeftControl, RightControl),
            shift: is_down(LeftShift, RightShift),
            alt: is_down(LeftAlt, RightAlt),
        }
    }

    /// As in "Ctrl+S".
    pub fn parse(label: &str) -> Option<Self> {
        let take = |label: &mut &str, prefix: &str| {
            let rest = label.strip_prefix(prefix);
            *label = rest.unwrap_or(label);
            rest.is_some()
        };
        let mut rest = label;
        let ctrl = take(&mut rest, "Ctrl+");
        let shift = take(&mut rest, "Shift+");
        let alt = take(&mut rest, "Alt+");
        let key = KeyCode::all().find(|key| can_end_chord(*key) && key_label(*key) == rest)?;
        Some(Self {
            key,
            ctrl,
            shift,
            alt,
        })
    }

    /// The chord that a person pressed in this frame to choose a shortcut.
    pub fn find_pressed(input: &InputFrame) -> Option<Self> {
        let key = input.keys.pressed.iter().find(|key| can_end_chord(*key))?;
        let down = keys_at_press(input);
        Some(Self::with_modifiers_of(read_key_label(key), down))
    }

    /// A key that types text or moves something by itself.
    pub fn is_plain(self) -> bool {
        let is_function_key = (F1..=F12).contains(&self.key);
        !self.ctrl && !self.alt && !is_function_key && self.key != Pause
    }

    /// Whether a text field that is typed in uses the chord itself.
    pub fn is_for_text_field(self, field: TypedField) -> bool {
        if self.is_plain() {
            return true;
        }
        if !self.ctrl || self.alt {
            return false;
        }
        match self.key {
            KeyY => field.holds_text || field.has_undone_typing,
            KeyZ => field.holds_text || (field.has_undone_typing && self.shift),
            KeyA | KeyC | KeyV | KeyX | Left | Right | Up | Down | Home | End | Backspace
            | Delete => true,
            _ => false,
        }
    }

    fn matches(self, keys: KeySet, down: KeySet) -> bool {
        let has_key = keys.iter().any(|place| read_key_label(place) == self.key);
        has_key && Self::with_modifiers_of(self.key, down) == self
    }
    /// With just these modifiers: F5 does not fire while Ctrl is down.
    pub fn was_pressed(self, input: &InputFrame) -> bool {
        self.matches(input.keys.pressed, keys_at_press(input))
    }
    pub fn is_held(self, input: &InputFrame) -> bool {
        self.matches(input.keys.down, input.keys.down)
    }
}

impl std::fmt::Display for KeyChord {
    fn fmt(&self, text: &mut std::fmt::Formatter) -> std::fmt::Result {
        for (is_held, name) in [
            (self.ctrl, "Ctrl+"),
            (self.shift, "Shift+"),
            (self.alt, "Alt+"),
        ] {
            if is_held {
                text.write_str(name)?;
            }
        }
        text.write_str(key_label(self.key))
    }
}

/// What the text field with the focus holds.
#[derive(Clone, Copy, Debug, Default)]
pub struct TypedField {
    pub holds_text: bool,
    pub has_undone_typing: bool,
}

/// A key that was pressed and that no shortcut can have, such as Caps Lock.
pub fn was_unusable_key_pressed(input: &InputFrame) -> bool {
    let is_unusable = |key: KeyCode| key == CapsLock || key.is_gamepad();
    input.keys.pressed.iter().any(is_unusable)
}

/// A held chord fires again as a held key does in a text field.
#[derive(Clone, Copy, Debug, Default)]
pub struct ChordRepeat {
    held: Option<(KeyChord, f64)>,
}

impl ChordRepeat {
    pub fn fires(&mut self, input: &InputFrame, chord: KeyChord, delta_sec: f64) -> bool {
        const DELAY_SEC: f64 = 0.275;
        const INTERVAL_SEC: f64 = 0.05;
        if chord.was_pressed(input) {
            self.held = Some((chord, 0.0));
            return true;
        }
        // A chord that got this meaning while it was already down does not repeat.
        self.held = self
            .held
            .filter(|(held, _)| *held == chord && chord.is_held(input));
        let Some((_, held_sec)) = &mut self.held else {
            return false;
        };
        let repeats = |sec: f64| {
            if sec < DELAY_SEC {
                -1.0
            } else {
                ((sec - DELAY_SEC) / INTERVAL_SEC).floor()
            }
        };
        let before = repeats(*held_sec);
        *held_sec += delta_sec;
        repeats(*held_sec) > before
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ShortcutCommand {
    ShowHelp,
    SaveScene,
    TogglePause,
    StopPlay,
    ReloadAll,
    StepOneTick,
    StepBackOneTick,
    RenameSelected,
    CycleVisualization,
    ToggleDebugDraw,
    FocusSelection,
    Undo,
    Redo,
    DuplicateSelected,
    DeleteSelected,
    SelectAll,
    CopySelected,
    CutSelected,
    PasteCopied,
    PlaySlower,
    PlayFaster,
    NewAiChat,
    ReleaseViewportFocus,
    ToggleImmersive,
    GizmoMove,
    GizmoRotate,
    GizmoScale,
    CaptureViewport,
    ToggleRecording,
    SearchCommands,
    OpenPreferences,
    OpenProjectSettings,
    ViewWireframe,
    ViewUnlit,
    ViewLit,
    ViewDetailLighting,
    ViewLightingOnly,
    ViewLightComplexity,
    ViewPerspective,
    ViewTop,
    ViewFront,
    ViewSide,
    SnapToFloor,
    ToggleHidden,
}

/// The headings of the key list in Editor Preferences.
#[derive(Clone, Copy, Debug, PartialEq, Eq, NamedEnum)]
pub enum ShortcutGroup {
    General,
    Edit,
    Play,
    View,
}

#[derive(Clone, Copy, Debug)]
pub struct Shortcut {
    pub command: ShortcutCommand,
    /// Its key in the preferences file and in {keys:...} of the help. People have saved these names.
    pub name: &'static str,
    pub group: ShortcutGroup,
    /// `Keymap` holds the one that the person chose.
    pub first_chord: KeyChord,
    pub repeats: bool,
    pub works_in_dialog: bool,
    pub works_in_game: bool,
    /// The only way out of a state, so it can change its key but not lose it.
    pub is_required: bool,
}

impl Shortcut {
    /// The string key of what it does.
    pub fn action_key(&self) -> String {
        format!("editor.shortcut.{}", self.name)
    }

    /// The string key of why it cannot have this chord.
    pub fn refuses(&self, chord: Option<KeyChord>) -> Option<&'static str> {
        let Some(chord) = chord else {
            return self
                .is_required
                .then_some("editor.preferences.key_required");
        };
        if chord == KeyChord::new(Escape) {
            Some("editor.preferences.key_escape")
        } else if self.works_in_dialog && chord.is_plain() {
            Some("editor.preferences.key_typing")
        } else if self.works_in_game && chord == KeyChord::new(chord.key) {
            Some("editor.preferences.key_in_game")
        } else {
            None
        }
    }

    const fn repeating(self) -> Self {
        Self {
            repeats: true,
            ..self
        }
    }
    const fn in_dialog(self) -> Self {
        Self {
            works_in_dialog: true,
            ..self
        }
    }
    const fn in_game(self) -> Self {
        Self {
            works_in_game: true,
            ..self
        }
    }
    const fn required(self) -> Self {
        Self {
            is_required: true,
            ..self
        }
    }
}

const fn row(
    command: ShortcutCommand,
    name: &'static str,
    group: ShortcutGroup,
    first_chord: KeyChord,
) -> Shortcut {
    Shortcut {
        command,
        name,
        group,
        first_chord,
        repeats: false,
        works_in_dialog: false,
        works_in_game: false,
        is_required: false,
    }
}

pub const SHORTCUTS: &[Shortcut] = &[
    row(ShowHelp, "show_help", General, KeyChord::new(F1)),
    row(
        SearchCommands,
        "search_commands",
        General,
        KeyChord::new(KeyP).ctrl(),
    ),
    row(
        OpenPreferences,
        "open_preferences",
        General,
        KeyChord::new(Comma).ctrl(),
    ),
    row(
        OpenProjectSettings,
        "open_project_settings",
        General,
        KeyChord::new(Comma).ctrl().shift(),
    ),
    row(RenameSelected, "rename_selected", Edit, KeyChord::new(F2)),
    row(SaveScene, "save_scene", General, KeyChord::new(KeyS).ctrl()).in_dialog(),
    row(
        CycleVisualization,
        "next_visualization",
        View,
        KeyChord::new(F3),
    ),
    row(ReloadAll, "reload_all", General, KeyChord::new(F5)),
    row(
        ReloadAll,
        "reload_all_second",
        General,
        KeyChord::new(KeyR).ctrl(),
    ),
    row(
        ToggleDebugDraw,
        "toggle_debug_draw",
        View,
        KeyChord::new(F6),
    ),
    row(StepBackOneTick, "step_back", Play, KeyChord::new(F7)).repeating(),
    row(TogglePause, "play_pause", Play, KeyChord::new(F8)),
    row(
        TogglePause,
        "play_pause_in_game",
        Play,
        KeyChord::new(F8).shift(),
    )
    .in_game(),
    row(StopPlay, "stop", Play, KeyChord::new(Escape).shift()).in_game(),
    row(StepOneTick, "step", Play, KeyChord::new(F9)).repeating(),
    row(
        TogglePause,
        "play_pause_second",
        Play,
        KeyChord::new(KeyP).alt(),
    ),
    row(TogglePause, "play_pause_third", Play, KeyChord::new(Pause)),
    row(PlaySlower, "play_slower", Play, KeyChord::new(Minus).ctrl()),
    row(
        PlayFaster,
        "play_faster",
        Play,
        KeyChord::new(Equals).ctrl(),
    ),
    row(FocusSelection, "focus_selection", Edit, KeyChord::new(KeyF)),
    row(GizmoMove, "gizmo_move", Edit, KeyChord::new(KeyW)),
    row(GizmoRotate, "gizmo_rotate", Edit, KeyChord::new(KeyE)),
    row(GizmoScale, "gizmo_scale", Edit, KeyChord::new(KeyR)),
    row(Undo, "undo", Edit, KeyChord::new(KeyZ).ctrl()).repeating(),
    row(Redo, "redo", Edit, KeyChord::new(KeyY).ctrl()).repeating(),
    row(
        Redo,
        "redo_second",
        Edit,
        KeyChord::new(KeyZ).ctrl().shift(),
    )
    .repeating(),
    row(SelectAll, "select_all", Edit, KeyChord::new(KeyA).ctrl()),
    row(
        CopySelected,
        "copy_selected",
        Edit,
        KeyChord::new(KeyC).ctrl(),
    ),
    row(
        CutSelected,
        "cut_selected",
        Edit,
        KeyChord::new(KeyX).ctrl(),
    ),
    row(
        PasteCopied,
        "paste_copied",
        Edit,
        KeyChord::new(KeyV).ctrl(),
    ),
    row(
        DuplicateSelected,
        "duplicate_selected",
        Edit,
        KeyChord::new(KeyD).ctrl(),
    ),
    row(
        DeleteSelected,
        "delete_selected",
        Edit,
        KeyChord::new(Delete),
    ),
    row(
        NewAiChat,
        "new_ai_chat",
        General,
        KeyChord::new(KeyN).ctrl(),
    ),
    row(
        ReleaseViewportFocus,
        "release_game_input",
        Play,
        KeyChord::new(F1).shift(),
    )
    .in_game()
    .required(),
    row(
        ToggleImmersive,
        "immersive",
        View,
        KeyChord::new(Enter).alt(),
    )
    .in_game()
    .required(),
    row(
        CaptureViewport,
        "capture_viewport",
        View,
        KeyChord::new(F11).shift(),
    )
    .in_game(),
    row(
        ToggleRecording,
        "record_viewport",
        View,
        KeyChord::new(F12).shift(),
    )
    .in_game(),
    row(
        ViewWireframe,
        "view_wireframe",
        View,
        KeyChord::new(Digit2).alt(),
    ),
    row(ViewUnlit, "view_unlit", View, KeyChord::new(Digit3).alt()),
    row(ViewLit, "view_lit", View, KeyChord::new(Digit4).alt()),
    row(
        ViewDetailLighting,
        "view_detail_lighting",
        View,
        KeyChord::new(Digit5).alt(),
    ),
    row(
        ViewLightingOnly,
        "view_lighting_only",
        View,
        KeyChord::new(Digit6).alt(),
    ),
    row(
        ViewLightComplexity,
        "view_light_complexity",
        View,
        KeyChord::new(Digit7).alt(),
    ),
    row(
        ViewPerspective,
        "view_perspective",
        View,
        KeyChord::new(KeyG).alt(),
    ),
    row(ViewTop, "view_top", View, KeyChord::new(KeyJ).alt()),
    row(ViewFront, "view_front", View, KeyChord::new(KeyH).alt()),
    row(ViewSide, "view_side", View, KeyChord::new(KeyK).alt()),
    row(SnapToFloor, "snap_to_floor", Edit, KeyChord::new(End)),
    row(ToggleHidden, "hide_selected", Edit, KeyChord::new(KeyH)),
];

pub fn find_shortcut(name: &str) -> Option<usize> {
    SHORTCUTS.iter().position(|shortcut| shortcut.name == name)
}
