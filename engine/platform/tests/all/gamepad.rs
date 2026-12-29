//! Gamepads that SDL itself simulates: everything after the driver runs as with a real one.
#![allow(unsafe_code)]

use std::sync::MutexGuard;

use plana_core::input::GamepadFamily;
use plana_core::input::{InputFrame, KeyCode};
use plana_platform::platform::{Platform, PlatformConfig, PlatformMode};
use plana_world::input::actions::{
    InputActionName as _, InputBindingsParams, UI_INPUT_CONTEXT, UiInputAction,
};
use sdl3::sys::gamepad::{
    SDL_GAMEPAD_AXIS_COUNT, SDL_GAMEPAD_AXIS_LEFTX, SDL_GAMEPAD_AXIS_LEFTY,
    SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, SDL_GAMEPAD_BUTTON_DPAD_RIGHT, SDL_GAMEPAD_BUTTON_SOUTH,
    SDL_GAMEPAD_BUTTON_WEST, SDL_GamepadAxis, SDL_GamepadButton,
};
use sdl3::sys::joystick::{
    SDL_AttachVirtualJoystick, SDL_CloseJoystick, SDL_DetachVirtualJoystick,
    SDL_JOYSTICK_TYPE_GAMEPAD, SDL_Joystick, SDL_JoystickID, SDL_OpenJoystick,
    SDL_SetJoystickVirtualAxis, SDL_SetJoystickVirtualButton, SDL_VirtualJoystickDesc,
};

use crate::sdl_alone;

const XBOX_ONE: (u16, u16) = (0x045e, 0x02ea);
const DUAL_SENSE: (u16, u16) = (0x054c, 0x0ce6);
const SWITCH_PRO: (u16, u16) = (0x057e, 0x2009);

struct VirtualGamepad {
    id: SDL_JoystickID,
    joystick: *mut SDL_Joystick,
}

// In all of these SDL runs, because a test makes its window before its gamepads and drops it after them, and the
// joystick stays open until `drop`.
impl VirtualGamepad {
    fn new((vendor_id, product_id): (u16, u16)) -> Self {
        let mut description = SDL_VirtualJoystickDesc::new();
        description.r#type = SDL_JOYSTICK_TYPE_GAMEPAD.0 as u16;
        description.vendor_id = vendor_id;
        description.product_id = product_id;
        description.naxes = SDL_GAMEPAD_AXIS_COUNT.0 as u16;
        description.nbuttons = SDL_GAMEPAD_BUTTON_DPAD_RIGHT.0 as u16 + 1;
        // SAFETY: the description holds no pointers and SDL copies it.
        let id = unsafe { SDL_AttachVirtualJoystick(&raw const description) };
        assert_ne!(id.0, 0, "{}", sdl3::get_error());
        // SAFETY: the id is a joystick's.
        let joystick = unsafe { SDL_OpenJoystick(id) };
        assert!(!joystick.is_null(), "{}", sdl3::get_error());
        Self { id, joystick }
    }
    fn button(&self, button: SDL_GamepadButton, down: bool) {
        // SAFETY: the joystick is open.
        assert!(unsafe { SDL_SetJoystickVirtualButton(self.joystick, button.0, down) });
    }
    fn stick(&self, axis: SDL_GamepadAxis, value: f32) {
        // SAFETY: the joystick is open.
        assert!(unsafe {
            SDL_SetJoystickVirtualAxis(self.joystick, axis.0, (value * 32767.0) as i16)
        });
    }
    /// A trigger rests at the lowest axis value.
    fn trigger(&self, axis: SDL_GamepadAxis, pull: f32) {
        self.stick(axis, pull * 2.0 - 1.0);
    }
}

impl Drop for VirtualGamepad {
    fn drop(&mut self) {
        // SAFETY: the joystick is open, and nothing uses it after this.
        unsafe {
            SDL_CloseJoystick(self.joystick);
            SDL_DetachVirtualJoystick(self.id);
        }
    }
}

/// A window on SDL's dummy video driver that sees only the simulated gamepads, not one plugged into this computer.
struct GamepadWindow {
    platform: Platform,
    tick: u64,
    _alone: MutexGuard<'static, ()>,
}

impl GamepadWindow {
    fn new() -> Self {
        let alone = sdl_alone();
        sdl3::hint::set("SDL_VIDEO_DRIVER", "dummy");
        sdl3::hint::set(
            "SDL_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT",
            "0x045e/0x02ea,0x054c/0x0ce6,0x057e/0x2009",
        );
        let config = PlatformConfig {
            mode: PlatformMode::Window,
            ..Default::default()
        };
        let platform = Platform::new(config).expect("a window on the dummy driver");
        let mut window = Self {
            platform,
            tick: 0,
            _alone: alone,
        };
        window.poll();
        assert!(window.platform.has_window_focus());
        window
    }
    fn poll(&mut self) -> InputFrame {
        self.tick += 1;
        self.platform.poll_events(self.tick, 1.0 / 60.0)
    }
}

#[test]
fn the_gamepad_used_last_drives_the_game() {
    let mut window = GamepadWindow::new();
    let xbox = VirtualGamepad::new(XBOX_ONE);
    let play_station = VirtualGamepad::new(DUAL_SENSE);
    assert!(window.poll().gamepad.is_some());
    assert_eq!(window.platform.gamepad_family(), GamepadFamily::Xbox);

    xbox.button(SDL_GAMEPAD_BUTTON_SOUTH, true);
    assert!(window.poll().was_key_pressed(KeyCode::GamepadSouth));

    play_station.button(SDL_GAMEPAD_BUTTON_WEST, true);
    let switched = window.poll();
    assert!(switched.was_key_pressed(KeyCode::GamepadWest));
    assert!(switched.was_key_released(KeyCode::GamepadSouth));
    assert_eq!(window.platform.gamepad_family(), GamepadFamily::PlayStation);

    xbox.stick(SDL_GAMEPAD_AXIS_LEFTY, -1.0);
    assert!(window.poll().gamepad.expect("a gamepad").left_stick.y > 0.9);
    assert_eq!(window.platform.gamepad_family(), GamepadFamily::Xbox);
}

#[test]
fn a_gamepad_can_be_unplugged_and_plugged_in_while_the_game_runs() {
    let mut window = GamepadWindow::new();
    let play_station = VirtualGamepad::new(DUAL_SENSE);
    let switch = VirtualGamepad::new(SWITCH_PRO);
    play_station.button(SDL_GAMEPAD_BUTTON_SOUTH, true);
    assert!(window.poll().is_key_down(KeyCode::GamepadSouth));

    drop(play_station);
    let one_left = window.poll();
    assert!(one_left.was_key_released(KeyCode::GamepadSouth));
    assert!(!one_left.last_gamepad_unplugged);
    assert_eq!(window.platform.gamepad_family(), GamepadFamily::Switch);

    drop(switch);
    let none_left = window.poll();
    assert!(none_left.last_gamepad_unplugged);
    assert_eq!(none_left.gamepad, None);
    assert!(!window.poll().last_gamepad_unplugged);

    let again = VirtualGamepad::new(DUAL_SENSE);
    again.button(SDL_GAMEPAD_BUTTON_SOUTH, true);
    assert!(window.poll().was_key_pressed(KeyCode::GamepadSouth));
    assert_eq!(window.platform.gamepad_family(), GamepadFamily::PlayStation);
}

#[test]
fn a_trigger_pull_is_one_key_press() {
    let mut window = GamepadWindow::new();
    let gamepad = VirtualGamepad::new(XBOX_ONE);
    assert!(!window.poll().is_key_down(KeyCode::GamepadRightTrigger));

    gamepad.trigger(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 0.35);
    assert!(window.poll().was_key_pressed(KeyCode::GamepadRightTrigger));
    gamepad.trigger(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 0.25);
    let trembling = window.poll();
    assert!(trembling.is_key_down(KeyCode::GamepadRightTrigger));
    assert!(!trembling.is_key_down(KeyCode::GamepadLeftTrigger));
    gamepad.trigger(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 0.1);
    assert!(window.poll().was_key_released(KeyCode::GamepadRightTrigger));
}

#[test]
fn a_left_stick_push_moves_a_menu_by_one_step() {
    let mut window = GamepadWindow::new();
    let gamepad = VirtualGamepad::new(XBOX_ONE);
    let bindings = InputBindingsParams::default();
    let moved =
        |action, frame: &InputFrame| bindings.was_action_pressed(*UI_INPUT_CONTEXT, action, frame);

    gamepad.stick(SDL_GAMEPAD_AXIS_LEFTY, 0.8);
    assert!(moved(UiInputAction::UiDown.id(), &window.poll()));

    gamepad.stick(SDL_GAMEPAD_AXIS_LEFTX, 0.9);
    let diagonal = window.poll();
    assert!(!moved(UiInputAction::UiDown.id(), &diagonal));
    assert!(!moved(UiInputAction::UiRight.id(), &diagonal));

    gamepad.stick(SDL_GAMEPAD_AXIS_LEFTY, 0.0);
    assert!(moved(UiInputAction::UiRight.id(), &window.poll()));
}

#[test]
fn two_local_players_each_play_with_their_own_gamepad() {
    let mut window = GamepadWindow::new();
    let first = VirtualGamepad::new(XBOX_ONE);
    let second = VirtualGamepad::new(DUAL_SENSE);
    window.poll();
    first.button(SDL_GAMEPAD_BUTTON_WEST, true);
    assert!(!window.poll().player_gamepads[0].connected);

    window.platform.set_local_player_count(2);
    first.button(SDL_GAMEPAD_BUTTON_SOUTH, true);
    second.stick(SDL_GAMEPAD_AXIS_LEFTY, -1.0);
    let both = window.poll();
    let first_player = usize::from(
        !both
            .for_local_player(0)
            .was_key_pressed(KeyCode::GamepadSouth),
    );
    let second_player = 1 - first_player;
    assert!(
        both.for_local_player(first_player)
            .was_key_pressed(KeyCode::GamepadSouth)
    );
    assert_eq!(
        both.for_local_player(first_player)
            .gamepad
            .expect("a gamepad")
            .left_stick
            .y,
        0.0
    );
    assert!(
        !both
            .for_local_player(second_player)
            .is_key_down(KeyCode::GamepadSouth)
    );
    assert!(
        both.for_local_player(second_player)
            .gamepad
            .expect("a gamepad")
            .left_stick
            .y
            > 0.9
    );

    first.button(SDL_GAMEPAD_BUTTON_SOUTH, false);
    assert!(
        window
            .poll()
            .for_local_player(first_player)
            .was_key_released(KeyCode::GamepadSouth)
    );

    first.button(SDL_GAMEPAD_BUTTON_SOUTH, true);
    window.poll();
    drop(first);
    let unplugged = window.poll();
    let left = unplugged.for_local_player(first_player);
    assert!(!left.is_key_down(KeyCode::GamepadSouth));
    assert!(left.was_key_released(KeyCode::GamepadSouth));
    assert_eq!(unplugged.for_local_player(first_player).gamepad, None);
    assert!(unplugged.for_local_player(second_player).gamepad.is_some());
}
