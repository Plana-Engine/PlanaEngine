//! The input that an agent plays the game with, frame by frame.

use std::collections::BTreeMap;

use plana_core::bail;
use plana_core::error::{Result, ResultContext};
use plana_core::json::Json;
use plana_core::math::Vec2;
use plana_core::names::find_closest_name;
use plana_core::reflect::{NamedEnum, Reflect};
use plana_core::string_id::StringId;
use plana_platform::input::{
    GamepadAnalog, InputFrame, KeyCode, KeySet, MAX_LOCAL_PLAYERS, TextEdit, TextInputFrame,
};
use plana_platform::input_actions::InputBindingsParams;
use plana_runtime::runtime::Runtime;

#[derive(Clone, Debug, Reflect)]
pub struct SimulatedGamepad {
    /// Gamepad KeyCode names held this frame
    keys: Vec<String>,
    /// [right, up], each -1 to 1, before the deadzone
    left_stick: Vec2,
    /// [right, up], each -1 to 1, before the deadzone
    right_stick: Vec2,
    #[field(range(0.0, 1.0))]
    left_trigger: f32,
    #[field(range(0.0, 1.0))]
    right_trigger: f32,
}

/// One frame of input; Repeat sends it N frames
#[derive(Clone, Debug, Reflect)]
pub struct SimulatedInput {
    /// [right, forward], each -1 to 1
    move_axis: Vec2,
    look_delta: Vec2,
    /// [x, y] pixels of the game view, from its top left; left out = no pointer
    pointer: Option<Vec2>,
    /// KeyCode names held this frame
    keys: Vec<String>,
    /// Input action names
    actions: Vec<String>,
    /// Input axis name -> value
    axes: BTreeMap<StringId, f32>,
    /// Each local player's gamepad, player 0 first; Keys, Actions and Axes above are player 0's
    gamepads: Vec<SimulatedGamepad>,
    /// Text a person types into the game's text field that was clicked before; Keys edit it, e.g. Enter
    typed_text: String,
    #[field(default = 1, range(1.0, 10_000.0))]
    repeat: u32,
}

#[derive(Default)]
pub struct StagedInputs {
    pub frames: Vec<InputFrame>,
    /// The input context that answered each action name.
    pub action_contexts: Json,
    pub axis_contexts: Json,
}

fn read_keys(names: &[String], from: &str) -> Result<KeySet> {
    let read = |name: &String| {
        if let Some(key) = KeyCode::from_name(name) {
            return Ok(key);
        }
        let known = KeyCode::ALL.iter().map(|(known, _)| *known);
        match find_closest_name(name, known) {
            Some(near) => {
                bail!("unknown KeyCode name '{name}' in '{from}'; did you mean '{near}'?")
            }
            None => bail!(
                "unknown KeyCode name '{name}' in '{from}' (e.g. KeyW, Space, MouseLeft, GamepadSouth)"
            ),
        }
    };
    names.iter().map(read).collect()
}

/// Gives each player a gamepad as the platform does: player 0's is what the frame already does on one.
fn hold_gamepads(given: &[SimulatedGamepad], frame: &mut InputFrame) -> Result<()> {
    if given.len() > MAX_LOCAL_PLAYERS {
        bail!(
            "{} entries in 'Inputs.Gamepads', but at most {MAX_LOCAL_PLAYERS} can play",
            given.len()
        );
    }
    let first = &mut frame.player_gamepads[0];
    first.connected = frame.gamepad.is_some();
    first.analog = frame.gamepad.unwrap_or_default();
    let held = frame.keys.down.iter().filter(|key| key.is_gamepad());
    first.keys.down = held.collect();
    for (given, gamepad) in given.iter().zip(&mut frame.player_gamepads) {
        let keys = read_keys(&given.keys, "Inputs.Gamepads")?;
        gamepad.connected = true;
        gamepad.keys.down.add_all(keys);
        frame.keys.down.add_all(gamepad.keys.down);
        let down_stick = Vec2::new(given.right_stick.x, -given.right_stick.y);
        gamepad.analog = GamepadAnalog {
            left_stick: gamepad.analog.left_stick + given.left_stick,
            right_stick: gamepad.analog.right_stick + down_stick,
            left_trigger: given.left_trigger,
            right_trigger: given.right_trigger,
        };
    }
    // A single player reads the frame itself.
    let first = &frame.player_gamepads[0];
    frame.gamepad = first.connected.then_some(first.analog);
    Ok(())
}

impl StagedInputs {
    fn make_frame(&mut self, input: &SimulatedInput, runtime: &Runtime) -> Result<InputFrame> {
        let bindings = runtime.world.tuning::<InputBindingsParams>();
        let context = runtime.input_context();
        let pointer = input.pointer;
        let mut frame = InputFrame {
            injected_move: input.move_axis,
            look_delta: input.look_delta,
            pointer_position: pointer.map(|pixels| runtime.game_view_to_window(pixels)),
            ..InputFrame::default()
        };
        frame.keys.down = read_keys(&input.keys, "Inputs.Keys")?;
        if !input.typed_text.is_empty() {
            frame.text.type_text(&input.typed_text);
        }
        for action in &input.actions {
            let found = bindings.press_action(context, StringId::new(action), &mut frame);
            let found = found.context("Inputs.Actions")?;
            self.action_contexts.set(action.as_str(), found.text());
        }
        for (&axis, &value) in &input.axes {
            let found = bindings.push_axis(context, axis, value, &mut frame);
            let found = found.context("Inputs.Axes")?;
            self.axis_contexts.set(axis.text(), found.text());
        }
        hold_gamepads(&input.gamepads, &mut frame)?;
        Ok(frame)
    }
}

/// A key edits text once when it goes down, like the first press of a real key.
fn add_text_edits(held_before: KeySet, frame: &mut InputFrame) {
    let down = frame.keys.down;
    let is_down = |keys: [KeyCode; 2]| keys.iter().any(|&key| down.contains(key));
    let edits = down.without(held_before).iter().map(|key| TextEdit::Key {
        key,
        shift: is_down([KeyCode::LeftShift, KeyCode::RightShift]),
        control: is_down([KeyCode::LeftControl, KeyCode::RightControl]),
        alt: is_down([KeyCode::LeftAlt, KeyCode::RightAlt]),
    });
    frame.text.edits.extend(edits);
}

/// Checks and expands all of the input before any frame runs.
pub fn stage_inputs(inputs: &[SimulatedInput], runtime: &Runtime) -> Result<StagedInputs> {
    const MOST_FRAMES: usize = 100_000;
    let mut staged = StagedInputs {
        frames: Vec::new(),
        action_contexts: Json::object(),
        axis_contexts: Json::object(),
    };
    for input in inputs {
        let mut frame = staged.make_frame(input, runtime)?;
        let repeat = input.repeat as usize;
        if staged.frames.len() + repeat > MOST_FRAMES {
            bail!("total expanded 'Inputs' count exceeds safety cap ({MOST_FRAMES})");
        }
        let held_before = staged.frames.last().map(|last| last.keys.down);
        add_text_edits(held_before.unwrap_or_default(), &mut frame);
        // Only the first of the repeated frames types.
        let repeated = InputFrame {
            text: TextInputFrame::default(),
            ..frame.clone()
        };
        staged.frames.push(frame);
        let rest = std::iter::repeat_n(repeated, repeat - 1);
        staged.frames.extend(rest);
    }
    Ok(staged)
}
