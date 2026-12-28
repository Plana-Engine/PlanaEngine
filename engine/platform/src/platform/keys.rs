use sdl3::keyboard::{Keycode, Mod, Scancode};
use sdl3::mouse::MouseButton;

use plana_core::NamedEnum;
use plana_core::input::KeyCode;

const KEYS: [(Scancode, KeyCode); 98] = [
    (Scancode::A, KeyCode::KeyA),
    (Scancode::B, KeyCode::KeyB),
    (Scancode::C, KeyCode::KeyC),
    (Scancode::D, KeyCode::KeyD),
    (Scancode::E, KeyCode::KeyE),
    (Scancode::F, KeyCode::KeyF),
    (Scancode::G, KeyCode::KeyG),
    (Scancode::H, KeyCode::KeyH),
    (Scancode::I, KeyCode::KeyI),
    (Scancode::J, KeyCode::KeyJ),
    (Scancode::K, KeyCode::KeyK),
    (Scancode::L, KeyCode::KeyL),
    (Scancode::M, KeyCode::KeyM),
    (Scancode::N, KeyCode::KeyN),
    (Scancode::O, KeyCode::KeyO),
    (Scancode::P, KeyCode::KeyP),
    (Scancode::Q, KeyCode::KeyQ),
    (Scancode::R, KeyCode::KeyR),
    (Scancode::S, KeyCode::KeyS),
    (Scancode::T, KeyCode::KeyT),
    (Scancode::U, KeyCode::KeyU),
    (Scancode::V, KeyCode::KeyV),
    (Scancode::W, KeyCode::KeyW),
    (Scancode::X, KeyCode::KeyX),
    (Scancode::Y, KeyCode::KeyY),
    (Scancode::Z, KeyCode::KeyZ),
    (Scancode::_0, KeyCode::Digit0),
    (Scancode::_1, KeyCode::Digit1),
    (Scancode::_2, KeyCode::Digit2),
    (Scancode::_3, KeyCode::Digit3),
    (Scancode::_4, KeyCode::Digit4),
    (Scancode::_5, KeyCode::Digit5),
    (Scancode::_6, KeyCode::Digit6),
    (Scancode::_7, KeyCode::Digit7),
    (Scancode::_8, KeyCode::Digit8),
    (Scancode::_9, KeyCode::Digit9),
    (Scancode::F1, KeyCode::F1),
    (Scancode::F2, KeyCode::F2),
    (Scancode::F3, KeyCode::F3),
    (Scancode::F4, KeyCode::F4),
    (Scancode::F5, KeyCode::F5),
    (Scancode::F6, KeyCode::F6),
    (Scancode::F7, KeyCode::F7),
    (Scancode::F8, KeyCode::F8),
    (Scancode::F9, KeyCode::F9),
    (Scancode::F10, KeyCode::F10),
    (Scancode::F11, KeyCode::F11),
    (Scancode::F12, KeyCode::F12),
    (Scancode::Space, KeyCode::Space),
    (Scancode::Return, KeyCode::Enter),
    (Scancode::KpEnter, KeyCode::Enter),
    (Scancode::Escape, KeyCode::Escape),
    (Scancode::Backspace, KeyCode::Backspace),
    (Scancode::Tab, KeyCode::Tab),
    (Scancode::LShift, KeyCode::LeftShift),
    (Scancode::RShift, KeyCode::RightShift),
    (Scancode::LCtrl, KeyCode::LeftControl),
    (Scancode::RCtrl, KeyCode::RightControl),
    (Scancode::LAlt, KeyCode::LeftAlt),
    (Scancode::RAlt, KeyCode::RightAlt),
    (Scancode::Up, KeyCode::Up),
    (Scancode::Down, KeyCode::Down),
    (Scancode::Left, KeyCode::Left),
    (Scancode::Right, KeyCode::Right),
    (Scancode::Home, KeyCode::Home),
    (Scancode::End, KeyCode::End),
    (Scancode::PageUp, KeyCode::PageUp),
    (Scancode::PageDown, KeyCode::PageDown),
    (Scancode::Insert, KeyCode::Insert),
    (Scancode::Delete, KeyCode::Delete),
    (Scancode::CapsLock, KeyCode::CapsLock),
    (Scancode::Minus, KeyCode::Minus),
    (Scancode::Equals, KeyCode::Equals),
    (Scancode::LeftBracket, KeyCode::LeftBracket),
    (Scancode::RightBracket, KeyCode::RightBracket),
    (Scancode::Backslash, KeyCode::Backslash),
    (Scancode::Semicolon, KeyCode::Semicolon),
    (Scancode::Apostrophe, KeyCode::Apostrophe),
    (Scancode::Grave, KeyCode::Grave),
    (Scancode::Comma, KeyCode::Comma),
    (Scancode::Period, KeyCode::Period),
    (Scancode::Slash, KeyCode::Slash),
    (Scancode::Kp0, KeyCode::Numpad0),
    (Scancode::Kp1, KeyCode::Numpad1),
    (Scancode::Kp2, KeyCode::Numpad2),
    (Scancode::Kp3, KeyCode::Numpad3),
    (Scancode::Kp4, KeyCode::Numpad4),
    (Scancode::Kp5, KeyCode::Numpad5),
    (Scancode::Kp6, KeyCode::Numpad6),
    (Scancode::Kp7, KeyCode::Numpad7),
    (Scancode::Kp8, KeyCode::Numpad8),
    (Scancode::Kp9, KeyCode::Numpad9),
    (Scancode::KpPlus, KeyCode::NumpadAdd),
    (Scancode::KpMinus, KeyCode::NumpadSubtract),
    (Scancode::KpMultiply, KeyCode::NumpadMultiply),
    (Scancode::KpDivide, KeyCode::NumpadDivide),
    (Scancode::KpPeriod, KeyCode::NumpadDecimal),
    (Scancode::Pause, KeyCode::Pause),
];

pub fn key_of(scancode: Scancode) -> Option<KeyCode> {
    KEYS.iter()
        .find(|(known, _)| *known == scancode)
        .map(|(_, key)| *key)
}

pub fn key_of_mouse_button(button: MouseButton) -> Option<KeyCode> {
    match button {
        MouseButton::Left => Some(KeyCode::MouseLeft),
        MouseButton::Right => Some(KeyCode::MouseRight),
        MouseButton::Middle => Some(KeyCode::MouseMiddle),
        MouseButton::X1 => Some(KeyCode::MouseX1),
        MouseButton::X2 => Some(KeyCode::MouseX2),
        MouseButton::Unknown => None,
    }
}

/// The letter that the person's keyboard layout has on a key; any other key as it is. Shortcuts go by the letter, and a
/// game's keys by their place.
pub fn read_key_label(place: KeyCode) -> KeyCode {
    let letter = || {
        let (scancode, _) = KEYS.iter().find(|(_, key)| *key == place)?;
        let printed = Keycode::from_scancode(*scancode, Mod::empty(), false)?;
        KeyCode::from_name(&format!("Key{}", printed.name()))
    };
    if place <= KeyCode::KeyZ {
        letter().unwrap_or(place)
    } else {
        place
    }
}

pub fn edits_text(key: KeyCode) -> bool {
    use KeyCode as K;
    matches!(
        key,
        K::Backspace
            | K::Insert
            | K::Delete
            | K::Left
            | K::Right
            | K::Up
            | K::Down
            | K::Home
            | K::End
            | K::Enter
            | K::Escape
            | K::Tab
            | K::KeyA
            | K::KeyC
            | K::KeyV
            | K::KeyX
            | K::KeyY
            | K::KeyZ
    )
}
