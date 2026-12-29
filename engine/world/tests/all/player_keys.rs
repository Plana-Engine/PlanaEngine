//! The keys that the player chose instead of the game's.

use plana_core::input::KeyCode;
use plana_core::string_id::StringId;
use plana_world::input::actions::{InputBindingsParams, MOVE_FORWARD};
use plana_world::input::player_keys::{ControlSettings, ControlSettingsRequest};
use plana_world::player_settings::PlayerSettings;

use crate::id;
use crate::input_bindings::patched;

const GAME: &str = r#"{"contexts": {"Default": {
    "move": {"forward": ["KeyW"], "backward": ["KeyS"], "left": ["KeyA"], "right": ["KeyD"]},
    "actions": {"jump": ["Space", "GamepadSouth"], "crouch": ["LeftControl", "KeyC", "GamepadEast"], "wave": []}
}}}"#;

fn choose(
    settings: &mut ControlSettings,
    game: &InputBindingsParams,
    action: StringId,
    key: KeyCode,
) {
    let asked = ControlSettingsRequest {
        context: id("Default"),
        action,
        key,
    };
    settings.choose(game, &asked);
}
fn keys(settings: &ControlSettings, game: &InputBindingsParams, action: StringId) -> Vec<KeyCode> {
    let bindings = settings.apply(game);
    bindings.find_action_keys(id("Default"), action).to_vec()
}

#[test]
fn a_chosen_key_replaces_those_of_its_device_and_is_swapped_with_who_had_it() {
    let game = patched(GAME);
    let mut settings = ControlSettings::default();
    choose(&mut settings, &game, id("jump"), KeyCode::KeyC);
    let on = |settings: &ControlSettings, action| keys(settings, &game, action);
    assert_eq!(
        on(&settings, id("jump")),
        [KeyCode::GamepadSouth, KeyCode::KeyC]
    );
    let crouch = [KeyCode::GamepadEast, KeyCode::LeftControl, KeyCode::Space];
    assert_eq!(on(&settings, id("crouch")), crouch);

    choose(&mut settings, &game, id("jump"), KeyCode::GamepadEast);
    assert_eq!(
        on(&settings, id("jump")),
        [KeyCode::KeyC, KeyCode::GamepadEast]
    );
    assert!(on(&settings, id("crouch")).contains(&KeyCode::GamepadSouth));

    choose(&mut settings, &game, *MOVE_FORWARD, KeyCode::Space);
    assert_eq!(on(&settings, *MOVE_FORWARD), [KeyCode::Space]);
    assert!(on(&settings, id("crouch")).contains(&KeyCode::KeyW));

    // It had no key to give in return, so both have it.
    choose(&mut settings, &game, id("wave"), KeyCode::Space);
    assert_eq!(on(&settings, *MOVE_FORWARD), [KeyCode::Space]);
    assert_eq!(on(&settings, id("wave")), [KeyCode::Space]);
}

#[test]
fn chosen_keys_are_kept_in_the_settings_and_outlive_their_action() {
    let game = patched(GAME);
    let mut settings = PlayerSettings::default();
    assert!(!settings.to_json().contains("controls"));
    choose(&mut settings.controls, &game, id("jump"), KeyCode::KeyJ);
    choose(&mut settings.controls, &game, id("unknown"), KeyCode::KeyK);
    assert_eq!(settings.controls.chosen.len(), 1);
    assert_eq!(
        PlayerSettings::from_json(settings.to_json()).unwrap(),
        settings
    );

    let without_jump = InputBindingsParams::default();
    assert_eq!(settings.controls.apply(&without_jump), without_jump);
}
