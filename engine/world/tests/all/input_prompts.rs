use plana_core::asset_path::TexturePath;
use plana_core::input::GamepadFamily;
use plana_core::input::{GamepadAnalog, InputFrame, KeyCode};
use plana_core::math::Vec2;
use plana_world::input::actions::{DEFAULT_INPUT_CONTEXT, InputBindingsParams};
use plana_world::input::prompts::{
    InputDeviceKind, InputPromptImage, InputPromptParams, resolve_action_images,
    resolve_input_device,
};

use crate::{id, repository};

const KEYBOARD: (InputDeviceKind, GamepadFamily) =
    (InputDeviceKind::KeyboardMouse, GamepadFamily::Xbox);
const XBOX: (InputDeviceKind, GamepadFamily) = (InputDeviceKind::Gamepad, GamepadFamily::Xbox);
const PLAY_STATION: (InputDeviceKind, GamepadFamily) =
    (InputDeviceKind::Gamepad, GamepadFamily::PlayStation);

fn image(
    images: &InputPromptParams,
    (device, family): (InputDeviceKind, GamepadFamily),
    action: &str,
) -> String {
    let mut bindings = InputBindingsParams::default();
    let actions = &mut bindings
        .contexts
        .entry(*DEFAULT_INPUT_CONTEXT)
        .or_default()
        .actions;
    actions.insert(
        id("interact"),
        [KeyCode::KeyE, KeyCode::KeyF, KeyCode::GamepadWest].into(),
    );
    actions.insert(id("jump"), [KeyCode::Space, KeyCode::GamepadSouth].into());
    actions.insert(id("primary_action"), [KeyCode::MouseLeft].into());
    actions.insert(id("sprint"), [KeyCode::LeftShift].into());
    let found = resolve_action_images(&bindings, *DEFAULT_INPUT_CONTEXT, images, device, family);
    found
        .get(&id(action))
        .map_or("<none>", |image| image.as_str())
        .to_owned()
}

#[test]
fn the_last_used_device_follows_gamepad_and_keyboard_or_mouse_use() {
    use InputDeviceKind::{Gamepad, KeyboardMouse};
    let pressed = |key| {
        let mut frame = InputFrame::default();
        frame.keys.record(key, true);
        frame
    };
    let stick = |x, y| InputFrame {
        gamepad: Some(GamepadAnalog {
            left_stick: Vec2::new(x, y),
            ..Default::default()
        }),
        ..Default::default()
    };
    let mouse = InputFrame {
        look_delta: Vec2::new(3.0, 0.0),
        ..Default::default()
    };
    let unplugged = InputFrame {
        last_gamepad_unplugged: true,
        ..Default::default()
    };

    assert_eq!(
        resolve_input_device(&pressed(KeyCode::GamepadSouth), KeyboardMouse),
        Gamepad
    );
    assert_eq!(resolve_input_device(&stick(0.0, 0.0), Gamepad), Gamepad);
    assert_eq!(
        resolve_input_device(&pressed(KeyCode::KeyE), Gamepad),
        KeyboardMouse
    );
    assert_eq!(
        resolve_input_device(&stick(0.0, 0.9), KeyboardMouse),
        Gamepad
    );
    assert_eq!(resolve_input_device(&mouse, Gamepad), KeyboardMouse);
    assert_eq!(
        resolve_input_device(&stick(0.1, 0.0), KeyboardMouse),
        KeyboardMouse
    );
    assert_eq!(resolve_input_device(&unplugged, Gamepad), KeyboardMouse);
}

#[test]
fn every_engine_input_prompt_image_is_in_the_content_folder() {
    let images = InputPromptParams::default();
    for list in [
        &images.keyboard_mouse,
        &images.xbox,
        &images.play_station,
        &images.switch,
    ] {
        assert_ne!(list.as_slice(), []);
        for entry in list {
            let name = entry
                .image
                .as_str()
                .strip_prefix("engine://")
                .expect("an engine image");
            assert!(
                repository().join("engine/content").join(name).exists(),
                "{name}"
            );
        }
    }
    assert_eq!(
        images.keyboard_mouse.len() + images.xbox.len(),
        KeyCode::all().count()
    );
}

#[test]
fn each_action_shows_its_first_bound_key_of_the_device_in_use() {
    let images = InputPromptParams::default();
    assert_eq!(
        image(&images, KEYBOARD, "interact"),
        "engine://ui/input_prompts/keyboard/e.png"
    );
    assert_eq!(
        image(&images, XBOX, "interact"),
        "engine://ui/input_prompts/xbox/west.png"
    );
    assert_eq!(
        image(&images, PLAY_STATION, "interact"),
        "engine://ui/input_prompts/playstation/west.png"
    );
    assert_eq!(
        image(&images, KEYBOARD, "primary_action"),
        "engine://ui/input_prompts/mouse/left.png"
    );
    assert_eq!(image(&images, XBOX, "primary_action"), "<none>");
}

#[test]
fn a_games_prompt_table_picks_engine_and_game_images_side_by_side() {
    let entry = |key, image: &str| InputPromptImage {
        key,
        image: TexturePath::from_text(image),
    };
    let images = InputPromptParams {
        keyboard_mouse: vec![
            entry(KeyCode::KeyE, "game://ui/prompts/hand_e"),
            entry(
                KeyCode::Space,
                "engine://ui/input_prompts/keyboard/space.png",
            ),
        ],
        ..Default::default()
    };
    assert_eq!(
        image(&images, KEYBOARD, "interact"),
        "game://ui/prompts/hand_e"
    );
    assert_eq!(
        image(&images, KEYBOARD, "jump"),
        "engine://ui/input_prompts/keyboard/space.png"
    );
    assert_eq!(image(&images, KEYBOARD, "sprint"), "<none>");
}
