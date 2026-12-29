//! What a person does with keyboard, mouse and gamepads in one frame, before the game's bindings give it a meaning.

use plana_core::NamedEnum;
use plana_core::math::Vec2;

/// A key by its place on an American keyboard, a mouse button or a gamepad button. Input recordings hold the numbers.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, PartialOrd, Ord, Hash, NamedEnum)]
#[repr(u8)]
pub enum KeyCode {
    #[default]
    KeyA,
    KeyB,
    KeyC,
    KeyD,
    KeyE,
    KeyF,
    KeyG,
    KeyH,
    KeyI,
    KeyJ,
    KeyK,
    KeyL,
    KeyM,
    KeyN,
    KeyO,
    KeyP,
    KeyQ,
    KeyR,
    KeyS,
    KeyT,
    KeyU,
    KeyV,
    KeyW,
    KeyX,
    KeyY,
    KeyZ,

    Digit0,
    Digit1,
    Digit2,
    Digit3,
    Digit4,
    Digit5,
    Digit6,
    Digit7,
    Digit8,
    Digit9,

    F1,
    F2,
    F3,
    F4,
    F5,
    F6,
    F7,
    F8,
    F9,
    F10,
    F11,
    F12,

    Space,
    Enter,
    Escape,
    Backspace,
    Tab,
    LeftShift,
    RightShift,
    LeftControl,
    RightControl,
    LeftAlt,
    RightAlt,
    Up,
    Down,
    Left,
    Right,
    Home,
    End,
    PageUp,
    PageDown,
    Insert,
    Delete,
    CapsLock,

    Minus,
    Equals,
    LeftBracket,
    RightBracket,
    Backslash,
    Semicolon,
    Apostrophe,
    Grave,
    Comma,
    Period,
    Slash,

    MouseLeft,
    MouseRight,
    MouseMiddle,
    MouseX1,
    MouseX2,

    GamepadSouth,
    GamepadEast,
    GamepadWest,
    GamepadNorth,
    GamepadLeftShoulder,
    GamepadRightShoulder,
    GamepadLeftStick,
    GamepadRightStick,
    GamepadStart,
    GamepadBack,
    GamepadLeftTrigger,
    GamepadRightTrigger,
    // The left stick as four keys, one held at a time, so a push moves a menu by one step.
    GamepadLeftStickUp,
    GamepadLeftStickDown,
    GamepadLeftStickLeft,
    GamepadLeftStickRight,
    GamepadDpadUp,
    GamepadDpadDown,
    GamepadDpadLeft,
    GamepadDpadRight,

    Numpad0,
    Numpad1,
    Numpad2,
    Numpad3,
    Numpad4,
    Numpad5,
    Numpad6,
    Numpad7,
    Numpad8,
    Numpad9,
    NumpadAdd,
    NumpadSubtract,
    NumpadMultiply,
    NumpadDivide,
    NumpadDecimal,

    Pause,
}

impl KeyCode {
    pub fn all() -> impl Iterator<Item = Self> {
        Self::ALL.iter().map(|(_, key)| *key)
    }
    pub fn is_modifier(self) -> bool {
        (Self::LeftShift..=Self::RightAlt).contains(&self)
    }
    pub fn is_mouse(self) -> bool {
        (Self::MouseLeft..=Self::MouseX2).contains(&self)
    }
    pub fn is_gamepad(self) -> bool {
        (Self::GamepadSouth..=Self::GamepadDpadRight).contains(&self)
    }
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct KeySet(u128);

const _: () = assert!(KeyCode::ALL.len() <= u128::BITS as usize);

impl KeySet {
    fn bit(key: KeyCode) -> u128 {
        1 << key as u8
    }
    pub fn contains(self, key: KeyCode) -> bool {
        self.0 & Self::bit(key) != 0
    }
    pub fn insert(&mut self, key: KeyCode) {
        self.0 |= Self::bit(key);
    }
    pub fn remove(&mut self, key: KeyCode) {
        self.0 &= !Self::bit(key);
    }
    pub fn set(&mut self, key: KeyCode, down: bool) {
        if down {
            self.insert(key);
        } else {
            self.remove(key);
        }
    }
    pub fn add_all(&mut self, other: Self) {
        self.0 |= other.0;
    }
    pub fn without(self, other: Self) -> Self {
        Self(self.0 & !other.0)
    }
    pub fn iter(self) -> impl Iterator<Item = KeyCode> {
        KeyCode::all().filter(move |key| self.contains(*key))
    }
}

impl FromIterator<KeyCode> for KeySet {
    fn from_iter<T: IntoIterator<Item = KeyCode>>(keys: T) -> Self {
        let mut set = Self::default();
        keys.into_iter().for_each(|key| set.insert(key));
        set
    }
}

/// People who can play on one machine, each with their own gamepad.
pub const MAX_LOCAL_PLAYERS: usize = 4;

/// The keys that are held, and those that went down or up in this frame.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Keys {
    pub down: KeySet,
    pub pressed: KeySet,
    pub released: KeySet,
}

impl Keys {
    /// Adds what changed between the keys held before and those held now.
    pub fn add_changes_since(&mut self, down_before: KeySet) {
        self.pressed.add_all(self.down.without(down_before));
        self.released.add_all(down_before.without(self.down));
    }
    pub fn record(&mut self, key: KeyCode, down: bool) {
        if down {
            self.pressed.insert(key);
        } else {
            self.released.insert(key);
        }
    }
    pub fn clear_changes(&mut self) {
        *self = Self {
            down: self.down,
            ..Self::default()
        };
    }
    fn add_changes_of(&mut self, other: &Self) {
        self.pressed.add_all(other.pressed);
        self.released.add_all(other.released);
    }
    fn hide_held(&mut self, keys: KeySet) {
        self.down = self.down.without(keys);
        self.released = self.released.without(keys);
    }
}

/// The sticks and triggers as the device gives them.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct GamepadAnalog {
    /// Up is positive.
    pub left_stick: Vec2,
    /// Down is positive, as with the mouse.
    pub right_stick: Vec2,
    pub left_trigger: f32,
    pub right_trigger: f32,
}

#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct GamepadFrame {
    pub connected: bool,
    pub keys: Keys,
    pub analog: GamepadAnalog,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum TextEdit {
    /// A key that edits text.
    Key {
        key: KeyCode,
        shift: bool,
        control: bool,
        alt: bool,
    },
    Typed(String),
}

#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct TextInputFrame {
    /// What an input method (Hangul, for example) has not finished yet.
    pub composition: String,
    /// In the order they came.
    pub edits: Vec<TextEdit>,
}

impl TextInputFrame {
    pub fn type_text(&mut self, text: &str) {
        if let Some(TextEdit::Typed(typed)) = self.edits.last_mut() {
            typed.push_str(text);
        } else {
            self.edits.push(TextEdit::Typed(text.to_owned()));
        }
    }
}

#[derive(Clone, Debug, PartialEq)]
pub struct InputFrame {
    pub tick: u64,
    pub delta_sec: f32,

    pub look_delta: Vec2,
    /// In window points; `None` while the pointer is outside the window.
    pub pointer_position: Option<Vec2>,
    pub scroll_delta: f32,

    // Only an agent or a test sets these three; a device fills `gamepad`.
    pub injected_left_stick: Vec2,
    pub injected_left_trigger: f32,
    pub injected_right_trigger: f32,

    /// `None` while no gamepad is read.
    pub gamepad: Option<GamepadAnalog>,
    pub last_gamepad_unplugged: bool,
    pub window_focused: bool,

    pub keys: Keys,
    /// What was down when the last key of this frame that is no modifier was pressed: a quick Ctrl+S goes down and up
    /// within one slow frame.
    pub down_at_press: Option<KeySet>,

    /// Each local player's own gamepad, while more than one person plays (`Platform::set_local_player_count`).
    /// Everything above is what all devices do together: menus and a single player take any of them.
    pub player_gamepads: [GamepadFrame; MAX_LOCAL_PLAYERS],

    pub quit_requested: bool,
    /// The window lost the focus, so every key came up without the person letting go of it.
    pub focus_lost: bool,
    pub injected: bool,
    /// Typing an injected frame brings for the game's own UI. A person's typing comes from `Platform::take_text_input`,
    /// which the Editor reads first, so text sent to the game never lands in an Editor field.
    pub text: TextInputFrame,
    /// Made for the game alone (`Platform::inject_game_input`): the pointer is on the game's picture, not in the window.
    pub for_game: bool,
}

impl Default for InputFrame {
    fn default() -> Self {
        Self {
            tick: 0,
            delta_sec: 0.0,
            look_delta: Vec2::ZERO,
            pointer_position: None,
            scroll_delta: 0.0,
            injected_left_stick: Vec2::ZERO,
            injected_left_trigger: 0.0,
            injected_right_trigger: 0.0,
            gamepad: None,
            last_gamepad_unplugged: false,
            window_focused: true,
            keys: Keys::default(),
            down_at_press: None,
            player_gamepads: [GamepadFrame::default(); MAX_LOCAL_PLAYERS],
            quit_requested: false,
            focus_lost: false,
            injected: false,
            text: TextInputFrame::default(),
            for_game: false,
        }
    }
}

impl InputFrame {
    pub fn is_key_down(&self, key: KeyCode) -> bool {
        self.keys.down.contains(key)
    }
    pub fn was_key_pressed(&self, key: KeyCode) -> bool {
        self.keys.pressed.contains(key)
    }
    pub fn was_key_released(&self, key: KeyCode) -> bool {
        self.keys.released.contains(key)
    }

    fn all_keys(&mut self) -> impl Iterator<Item = &mut Keys> {
        std::iter::once(&mut self.keys).chain(
            self.player_gamepads
                .iter_mut()
                .map(|gamepad| &mut gamepad.keys),
        )
    }
    pub fn consume_key_press(&mut self, key: KeyCode) {
        self.all_keys().for_each(|keys| keys.pressed.remove(key));
    }
    pub fn hide_held_keys(&mut self, hidden: KeySet) {
        self.all_keys().for_each(|keys| keys.hide_held(hidden));
    }
    pub fn clear_key_changes(&mut self) {
        self.all_keys().for_each(Keys::clear_changes);
    }
    /// Takes over the keys that went down or up in another frame.
    pub fn add_key_changes_of(&mut self, other: &Self) {
        self.keys.add_changes_of(&other.keys);
        for (gamepad, other) in self.player_gamepads.iter_mut().zip(&other.player_gamepads) {
            gamepad.keys.add_changes_of(&other.keys);
        }
    }

    /// What one of several local players does: their own gamepad, and for player 0 the keyboard and mouse too.
    #[must_use]
    pub fn for_local_player(&self, player: usize) -> Self {
        let mut own = self.clone();
        own.player_gamepads = Default::default();
        if player == 0 {
            // The keyboard and mouse stay; what the gamepads do together goes.
            let gamepad_keys: KeySet = KeyCode::all().filter(|key| key.is_gamepad()).collect();
            own.keys.hide_held(gamepad_keys);
            own.keys.pressed = own.keys.pressed.without(gamepad_keys);
        } else {
            own.clear_controls();
        }
        let gamepad = self
            .player_gamepads
            .get(player)
            .copied()
            .unwrap_or_default();
        own.keys.down.add_all(gamepad.keys.down);
        own.keys.add_changes_of(&gamepad.keys);
        own.gamepad = gamepad.connected.then_some(gamepad.analog);
        own
    }

    pub fn clear_controls(&mut self) {
        self.injected_left_stick = Vec2::ZERO;
        self.look_delta = Vec2::ZERO;
        self.scroll_delta = 0.0;
        self.injected_left_trigger = 0.0;
        self.injected_right_trigger = 0.0;
        self.gamepad = None;
        self.keys = Keys::default();
        self.player_gamepads = Default::default();
    }
}

/// What the mouse pointer looks like.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum PointerShape {
    #[default]
    Arrow,
    /// Over an edge that moves left and right.
    ResizeAcross,
    /// Over an edge that moves up and down.
    ResizeDown,
}

/// Gamepads that cannot be told show Xbox images: the Xbox layout is the common PC gamepad layout.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum GamepadFamily {
    #[default]
    Xbox,
    PlayStation,
    Switch,
}
