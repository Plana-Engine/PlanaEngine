use plana_core::input::{GamepadAnalog, KeyCode};
use plana_core::math::Vec2;
use plana_platform::gamepad_seats::GamepadSeats;

use crate::holding;

#[test]
fn later_players_get_the_gamepads_first_because_player_0_has_the_keyboard() {
    let mut seats = GamepadSeats::default();
    seats.connect(10);
    assert_eq!(seats.find_player(10), Some(0));

    seats.set_players(2);
    assert_eq!(seats.find_player(10), Some(1));
    seats.connect(11);
    assert_eq!(seats.find_player(10), Some(1));
    assert_eq!(seats.find_player(11), Some(0));

    seats.connect(12);
    assert_eq!(seats.find_player(12), None);
    seats.disconnect(10);
    assert_eq!(seats.find_player(12), Some(1));
    assert_eq!(seats.find_player(11), Some(0));

    seats.disconnect(12);
    assert_eq!(seats.find_player(12), None);
    seats.connect(13);
    assert_eq!(seats.find_player(13), Some(1));
}

#[test]
fn a_local_player_has_their_own_gamepad_and_only_player_0_the_keyboard() {
    let pushed = GamepadAnalog {
        left_stick: Vec2::new(1.0, 0.0),
        ..Default::default()
    };
    let mut all = holding(&[KeyCode::KeyW]);
    all.injected_left_stick = Vec2::new(0.0, 1.0);
    // What the gamepads do together: player 1 pressed South.
    all.keys.down.insert(KeyCode::GamepadSouth);
    all.gamepad = Some(pushed);
    let second = &mut all.player_gamepads[1];
    second.connected = true;
    second.keys.down.insert(KeyCode::GamepadSouth);
    second.keys.pressed.insert(KeyCode::GamepadSouth);
    second.analog = pushed;

    let player_0 = all.for_local_player(0);
    assert!(player_0.is_key_down(KeyCode::KeyW));
    assert_eq!(player_0.injected_left_stick.y, 1.0);
    assert!(!player_0.is_key_down(KeyCode::GamepadSouth));
    assert_eq!(player_0.gamepad, None);

    let player_1 = all.for_local_player(1);
    assert!(!player_1.is_key_down(KeyCode::KeyW));
    assert_eq!(player_1.injected_left_stick.y, 0.0);
    assert!(player_1.was_key_pressed(KeyCode::GamepadSouth));
    assert_eq!(player_1.gamepad, Some(pushed));

    let player_2 = all.for_local_player(2);
    assert!(!player_2.is_key_down(KeyCode::GamepadSouth));
    assert_eq!(player_2.gamepad, None);
}
