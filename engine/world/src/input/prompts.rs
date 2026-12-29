//! Which image shows each key or button in on-screen prompts.

use std::collections::BTreeMap;

use plana_core::NamedEnum;
use plana_core::Reflect;
use plana_core::asset_path::TexturePath;
use plana_core::engine_assets::INPUT_PROMPT_IMAGE_FOLDER;
use plana_core::string_id::StringId;

use crate::input::actions::{InputBindingsParams, InputContextBindings};
use plana_core::input::{GamepadFamily, InputFrame, KeyCode};

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum InputDeviceKind {
    #[default]
    KeyboardMouse,
    Gamepad,
}

impl InputDeviceKind {
    pub fn of(key: KeyCode) -> Self {
        if key.is_gamepad() {
            Self::Gamepad
        } else {
            Self::KeyboardMouse
        }
    }
}

/// The device the player used last: a gamepad button, stick or trigger push picks the gamepad; a key, mouse button,
/// mouse move or wheel picks keyboard and mouse, and so does unplugging the last gamepad; a frame with none of these
/// keeps the previous one.
pub fn resolve_input_device(frame: &InputFrame, previous: InputDeviceKind) -> InputDeviceKind {
    const ANALOG_USED_THRESHOLD: f32 = 0.5;
    let analog = frame.gamepad.unwrap_or_default();
    let pushes = [
        analog.left_stick.length(),
        analog.right_stick.length(),
        analog.left_trigger,
        analog.right_trigger,
    ];
    let pressed = |gamepad: bool| {
        frame
            .keys
            .pressed
            .iter()
            .any(|key| key.is_gamepad() == gamepad)
    };
    let mouse_moved =
        frame.look_delta.x != 0.0 || frame.look_delta.y != 0.0 || frame.scroll_delta != 0.0;
    if pressed(true) || pushes.iter().any(|&push| push > ANALOG_USED_THRESHOLD) {
        InputDeviceKind::Gamepad
    } else if pressed(false) || mouse_moved || frame.last_gamepad_unplugged {
        InputDeviceKind::KeyboardMouse
    } else {
        previous
    }
}

/// The image one key or button shows in prompts
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct InputPromptImage {
    pub key: KeyCode,
    /// Cooked image key (engine:// or game://)
    pub image: TexturePath,
}

/// The image of each key and gamepad button in on-screen input prompts, per device
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct InputPromptParams {
    /// Keyboard keys and mouse buttons
    #[field(default = keyboard_mouse_images())]
    pub keyboard_mouse: Vec<InputPromptImage>,
    /// Xbox gamepads and every gamepad of an unknown family
    #[field(default = gamepad_images("xbox"))]
    pub xbox: Vec<InputPromptImage>,
    /// PlayStation gamepads
    #[field(default = gamepad_images("playstation"))]
    pub play_station: Vec<InputPromptImage>,
    /// Nintendo Switch gamepads
    #[field(default = gamepad_images("switch"))]
    pub switch: Vec<InputPromptImage>,
}

/// "left_stick_up" for `GamepadLeftStickUp` without "gamepad_": the file names that
/// scripts/content/generate_input_prompt_icons.py writes.
fn file_stem(key: KeyCode, prefix: &str) -> String {
    let mut snake = String::new();
    for letter in key.name().chars() {
        if letter.is_ascii_uppercase() && snake.ends_with(|last: char| last.is_ascii_lowercase()) {
            snake.push('_');
        }
        snake.push(letter.to_ascii_lowercase());
    }
    snake
        .strip_prefix(prefix)
        .map_or(snake.clone(), str::to_owned)
}

fn engine_image(key: KeyCode, folder: &str, prefix: &str) -> InputPromptImage {
    let image = TexturePath::from_text(format!(
        "{INPUT_PROMPT_IMAGE_FOLDER}{folder}/{}.png",
        file_stem(key, prefix)
    ));
    InputPromptImage { key, image }
}

fn keyboard_mouse_images() -> Vec<InputPromptImage> {
    let image = |key: KeyCode| {
        if key.is_mouse() {
            engine_image(key, "mouse", "mouse_")
        } else {
            engine_image(key, "keyboard", "key_")
        }
    };
    KeyCode::all()
        .filter(|key| !key.is_gamepad())
        .map(image)
        .collect()
}

fn gamepad_images(folder: &str) -> Vec<InputPromptImage> {
    KeyCode::all()
        .filter(|key| key.is_gamepad())
        .map(|key| engine_image(key, folder, "gamepad_"))
        .collect()
}

impl InputPromptParams {
    pub fn find_image(
        &self,
        device: InputDeviceKind,
        family: GamepadFamily,
        key: KeyCode,
    ) -> Option<&TexturePath> {
        let images = match (device, family) {
            (InputDeviceKind::KeyboardMouse, _) => &self.keyboard_mouse,
            (InputDeviceKind::Gamepad, GamepadFamily::Xbox) => &self.xbox,
            (InputDeviceKind::Gamepad, GamepadFamily::PlayStation) => &self.play_station,
            (InputDeviceKind::Gamepad, GamepadFamily::Switch) => &self.switch,
        };
        images
            .iter()
            .find(|entry| entry.key == key)
            .map(|entry| &entry.image)
    }
}

/// The image of every bound action for one device: each action shows its first bound key of that device that has an
/// image. Actions with no such key are left out.
pub fn resolve_action_images(
    bindings: &InputBindingsParams,
    context: StringId,
    images: &InputPromptParams,
    device: InputDeviceKind,
    family: GamepadFamily,
) -> BTreeMap<StringId, TexturePath> {
    let image_of = |action: StringId| {
        let keys = bindings.find_action_keys(context, action);
        keys.iter()
            .filter(|key| InputDeviceKind::of(**key) == device)
            .find_map(|&key| images.find_image(device, family, key))
    };
    let contexts = bindings.contexts.values();
    let actions = contexts.flat_map(InputContextBindings::names_of_keys);
    actions
        .filter_map(|action| Some((action, image_of(action)?.clone())))
        .collect()
}
