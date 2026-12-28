use plana_core::math::Vec2;
use sdl3::GamepadSubsystem;
use sdl3::gamepad::{Axis, Button, Gamepad, GamepadType};
use sdl3::joystick::JoystickId;

use super::PlayerKeys;
use crate::gamepad_seats::GamepadSeats;
use plana_core::input::GamepadFamily;
use plana_core::input::{GamepadAnalog, GamepadFrame, InputFrame, KeyCode, KeySet};

const BUTTONS: [(Button, KeyCode); 14] = [
    (Button::South, KeyCode::GamepadSouth),
    (Button::East, KeyCode::GamepadEast),
    (Button::West, KeyCode::GamepadWest),
    (Button::North, KeyCode::GamepadNorth),
    (Button::LeftShoulder, KeyCode::GamepadLeftShoulder),
    (Button::RightShoulder, KeyCode::GamepadRightShoulder),
    (Button::LeftStick, KeyCode::GamepadLeftStick),
    (Button::RightStick, KeyCode::GamepadRightStick),
    (Button::Start, KeyCode::GamepadStart),
    (Button::Back, KeyCode::GamepadBack),
    (Button::DPadUp, KeyCode::GamepadDpadUp),
    (Button::DPadDown, KeyCode::GamepadDpadDown),
    (Button::DPadLeft, KeyCode::GamepadDpadLeft),
    (Button::DPadRight, KeyCode::GamepadDpadRight),
];

/// An analog control counts as a held key from `press` and until it falls under `release`, so a finger resting near one
/// value does not press it again and again.
struct AnalogKey {
    press: f32,
    release: f32,
}
const TRIGGER_KEY: AnalogKey = AnalogKey {
    press: 0.3,
    release: 0.2,
};
const STICK_KEY: AnalogKey = AnalogKey {
    press: 0.5,
    release: 0.4,
};

impl AnalogKey {
    fn is_held(&self, value: f32, was_held: bool) -> bool {
        value > if was_held { self.release } else { self.press }
    }
}

/// The one direction a stick is held in. It stays until the stick leaves it, so a diagonal push is one press.
fn stick_direction(stick: Vec2, previous: Option<KeyCode>) -> Option<KeyCode> {
    let directions = [
        (KeyCode::GamepadLeftStickUp, stick.y),
        (KeyCode::GamepadLeftStickDown, -stick.y),
        (KeyCode::GamepadLeftStickLeft, -stick.x),
        (KeyCode::GamepadLeftStickRight, stick.x),
    ];
    if directions
        .iter()
        .any(|&(key, pushed)| Some(key) == previous && STICK_KEY.is_held(pushed, true))
    {
        return previous;
    }
    let furthest = directions
        .into_iter()
        .reduce(|best, next| if next.1 > best.1 { next } else { best });
    furthest
        .filter(|(_, pushed)| STICK_KEY.is_held(*pushed, false))
        .map(|(key, _)| key)
}

fn normalize(axis: i16) -> f32 {
    (f32::from(axis) / 32767.0).max(-1.0)
}

struct OpenGamepad {
    id: JoystickId,
    handle: Gamepad,
    frame: GamepadFrame,
    stick_direction: Option<KeyCode>,
}

impl OpenGamepad {
    fn read(&mut self) {
        let axis = |axis| normalize(self.handle.axis(axis));
        let analog = GamepadAnalog {
            left_stick: Vec2::new(axis(Axis::LeftX), -axis(Axis::LeftY)),
            right_stick: Vec2::new(axis(Axis::RightX), axis(Axis::RightY)),
            left_trigger: axis(Axis::TriggerLeft).max(0.0),
            right_trigger: axis(Axis::TriggerRight).max(0.0),
        };
        let before = self.frame.keys.down;
        let mut down: KeySet = BUTTONS
            .iter()
            .filter(|(button, _)| self.handle.button(*button))
            .map(|(_, key)| *key)
            .collect();
        for (key, pull) in [
            (KeyCode::GamepadLeftTrigger, analog.left_trigger),
            (KeyCode::GamepadRightTrigger, analog.right_trigger),
        ] {
            down.set(key, TRIGGER_KEY.is_held(pull, before.contains(key)));
        }
        self.stick_direction = stick_direction(analog.left_stick, self.stick_direction);
        self.stick_direction
            .into_iter()
            .for_each(|key| down.insert(key));
        self.frame.connected = true;
        self.frame.analog = analog;
        self.frame.keys.down = down;
        self.frame.keys.add_changes_since(before);
    }

    fn release(&mut self) {
        let before = std::mem::take(&mut self.frame.keys.down);
        self.frame.keys.add_changes_since(before);
        self.frame = GamepadFrame {
            connected: true,
            keys: self.frame.keys,
            analog: GamepadAnalog::default(),
        };
        self.stick_direction = None;
    }
}

/// Every connected gamepad is open and read. Menus and a single player take the one used last; with more local players
/// each also has their own (`seats`).
pub struct Gamepads {
    open: Vec<OpenGamepad>,
    active: Option<JoystickId>,
    pub seats: GamepadSeats,
    player_keys: PlayerKeys,
    /// `None` when the system gives no gamepads.
    subsystem: Option<GamepadSubsystem>,
}

impl Gamepads {
    pub fn new(subsystem: Option<GamepadSubsystem>) -> Self {
        Self {
            open: Vec::new(),
            active: None,
            seats: GamepadSeats::default(),
            player_keys: PlayerKeys::default(),
            subsystem,
        }
    }

    pub fn any_connected(&self) -> bool {
        self.active.is_some()
    }

    pub fn connect(&mut self, id: JoystickId) {
        let Some(subsystem) = &self.subsystem else {
            return;
        };
        if self.open.iter().any(|gamepad| gamepad.id == id) {
            return;
        }
        match subsystem.open(id) {
            Ok(handle) => {
                log::info!(
                    "Connected gamepad '{}'",
                    handle.name().unwrap_or_else(|| "Gamepad".to_owned())
                );
                self.open.push(OpenGamepad {
                    id,
                    handle,
                    frame: GamepadFrame::default(),
                    stick_direction: None,
                });
                self.seats.connect(id.raw());
                self.active.get_or_insert(id);
            }
            Err(error) => log::warn!("A gamepad was connected but could not be opened: {error}"),
        }
    }

    pub fn disconnect(&mut self, id: JoystickId, frame: &mut InputFrame) {
        let before = self.open.len();
        self.open.retain(|gamepad| gamepad.id != id);
        if self.open.len() == before {
            return;
        }
        self.seats.disconnect(id.raw());
        if self.active == Some(id) {
            self.active = self.open.last().map(|gamepad| gamepad.id);
        }
        frame.last_gamepad_unplugged = self.open.is_empty();
        log::info!("Disconnected a gamepad ({} left)", self.open.len());
    }

    pub fn log_if_not_gamepad(&self, id: JoystickId) {
        if let Some(subsystem) = &self.subsystem
            && !subsystem.is_gamepad(id)
        {
            let name =
                super::sdl_calls::joystick_name(id).unwrap_or_else(|| "Unknown device".to_owned());
            log::info!(
                "'{name}' is connected, but SDL has no gamepad layout for it, so its input is not read"
            );
        }
    }

    /// `read` sees only what is held at the end of the poll; a tap within one frame is seen only here.
    pub fn record_button(
        &mut self,
        id: JoystickId,
        button: Button,
        down: bool,
        frame: &mut InputFrame,
    ) {
        let Some(gamepad) = self.open.iter_mut().find(|gamepad| gamepad.id == id) else {
            return;
        };
        if down {
            self.active = Some(id);
        }
        if let Some((_, key)) = BUTTONS.iter().find(|(known, _)| *known == button) {
            gamepad.frame.keys.record(*key, down);
            if self.active == Some(id) {
                frame.keys.record(*key, down);
            }
        }
    }

    pub fn record_axis(&mut self, id: JoystickId, value: i16) {
        if normalize(value).abs() > STICK_KEY.press
            && self.open.iter().any(|gamepad| gamepad.id == id)
        {
            self.active = Some(id);
        }
    }

    pub fn clear_key_changes(&mut self) {
        self.open
            .iter_mut()
            .for_each(|gamepad| gamepad.frame.keys.clear_changes());
    }
    pub fn release_all(&mut self) {
        self.open.iter_mut().for_each(OpenGamepad::release);
    }

    /// Returns the keys that the active gamepad holds down.
    pub fn read(&mut self, frame: &mut InputFrame, has_focus: bool, player_count: usize) -> KeySet {
        for gamepad in &mut self.open {
            if has_focus {
                gamepad.read();
            } else {
                gamepad.release();
            }
            if player_count > 1
                && let Some(player) = self.seats.find_player(gamepad.id.raw())
            {
                frame.player_gamepads[player] = gamepad.frame;
            }
        }
        self.player_keys.add_changes_to(frame);
        let Some(active) = self
            .open
            .iter()
            .find(|gamepad| Some(gamepad.id) == self.active)
        else {
            return KeySet::default();
        };
        frame.gamepad = has_focus.then_some(active.frame.analog);
        active.frame.keys.down
    }

    pub fn family(&self) -> GamepadFamily {
        let active = self
            .open
            .iter()
            .find(|gamepad| Some(gamepad.id) == self.active);
        match active.map(|gamepad| gamepad.handle.r#type()) {
            Some(GamepadType::PS3 | GamepadType::PS4 | GamepadType::PS5) => {
                GamepadFamily::PlayStation
            }
            Some(
                GamepadType::NintendoSwitchPro
                | GamepadType::NintendoSwitchJoyconLeft
                | GamepadType::NintendoSwitchJoyconRight
                | GamepadType::NintendoSwitchJoyconPair,
            ) => GamepadFamily::Switch,
            _ => GamepadFamily::Xbox,
        }
    }
}
