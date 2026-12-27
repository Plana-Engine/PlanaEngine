use plana_core::math::Vec2;
use plana_core::string_id::StringId;
use plana_gameplay::camera_rig::DrawnCameraInput;
use plana_gameplay::player::{MAX_PLAYER_SLOTS, PlayerInputs, Players};
use plana_platform::input::InputFrame;
use plana_platform::input_actions::{
    InputActionMap, InputBindingsParams, PointerState, ResolvedInputActions,
};
use plana_platform::input_prompts::{
    GamepadFamily, InputDeviceKind, InputPromptParams, resolve_action_images, resolve_input_device,
};
use plana_world::input::InputPrompts;

use super::Runtime;
use crate::input_log::clear_negative_zeros;
use crate::sequences::SequenceService;

/// What the prompts on the screen were last made for.
#[derive(Clone, Copy, PartialEq)]
struct PromptSource {
    device: InputDeviceKind,
    family: GamepadFamily,
    context: StringId,
    bindings_revision: u64,
    images_revision: u64,
}

#[derive(Default)]
pub(super) struct InputReader {
    actions: [InputActionMap; MAX_PLAYER_SLOTS],
    /// What frames without a tick saw, for the next tick.
    waiting: WaitingInput,
    pointer: Option<PointerState>,
    device: InputDeviceKind,
    prompts_made_for: Option<PromptSource>,
    held_back: bool,
    locks_mouse_without_click: bool,
    /// Sent by code instead of a person, for the next tick.
    submitted: [Option<ResolvedInputActions>; MAX_PLAYER_SLOTS],
}

#[derive(Default)]
struct WaitingInput {
    key_changes: InputFrame,
    scroll_delta: f32,
    look_delta: Vec2,
}

impl InputReader {
    pub fn forget_waiting(&mut self) {
        self.waiting = WaitingInput::default();
    }
    pub fn device(&self) -> InputDeviceKind {
        self.device
    }
    pub fn has_submitted(&self) -> bool {
        self.submitted.iter().any(Option::is_some)
    }
    pub fn put_submitted_into(&mut self, inputs: &mut PlayerInputs) {
        for (slot, submitted) in inputs.slots.iter_mut().zip(&mut self.submitted) {
            if let Some(actions) = submitted.take() {
                *slot = actions;
            }
        }
    }
}

impl WaitingInput {
    fn add(&mut self, frame: &InputFrame, turns_camera: bool) {
        self.key_changes.add_key_changes_of(frame);
        self.scroll_delta += frame.scroll_delta;
        if turns_camera {
            self.look_delta += frame.look_delta;
        }
    }
    fn move_into(&mut self, tick: &mut InputFrame) {
        let waiting = std::mem::take(self);
        tick.clear_key_changes();
        tick.add_key_changes_of(&waiting.key_changes);
        tick.scroll_delta = waiting.scroll_delta;
        tick.look_delta = waiting.look_delta;
    }
}

impl Runtime {
    /// The person works in a tool now, so the game and its UI get nothing from the devices.
    pub fn hold_input_back(&mut self, held_back: bool) {
        self.input.held_back = held_back;
    }
    pub(super) fn takes_device_input(&self) -> bool {
        !self.input.held_back
    }

    /// The person entered the game already, such as by a click on its view in a tool.
    pub fn lock_mouse_without_click(&mut self, without_click: bool) {
        self.input.locks_mouse_without_click = without_click;
    }
    pub(super) fn locks_mouse_without_click(&self) -> bool {
        self.input.locks_mouse_without_click
    }

    /// The input context of the first player.
    pub fn input_context(&self) -> StringId {
        Players::of(&self.world).input_context_of(0)
    }

    /// Whether a cutscene keeps the input from the players.
    pub(super) fn locks_player_input(&self) -> bool {
        let sequences = self.world.service::<SequenceService>();
        sequences.is_some_and(|sequences| sequences.locks_player_input(&self.world))
    }

    /// Plays one of the players after the first for one tick, instead of their gamepad. False for any other slot.
    pub fn submit_player_input(&mut self, slot: u32, actions: ResolvedInputActions) -> bool {
        match self.input.submitted.get_mut(slot as usize) {
            Some(submitted) if slot > 0 => {
                *submitted = Some(actions);
                true
            }
            _ => false,
        }
    }

    /// What the game takes of a frame of the devices.
    pub(super) fn read_frame_input(&mut self, devices: &InputFrame) -> InputFrame {
        let mut input = self.platform.take_game_input(devices);
        self.input.device = resolve_input_device(&input, self.input.device);
        self.update_input_prompts();
        self.give_input_to_ui(&mut input);
        let is_held_back = self.input.held_back && !input.for_game;
        if is_held_back {
            input.clear_controls();
            self.input.forget_waiting();
        }
        self.update_mouse_lock(&mut input);
        self.hide_keys_of_ui(&mut input);
        self.world.update_active_camera();
        let turns_camera = !is_held_back && (input.injected || self.platform.is_mouse_locked());
        self.input.waiting.add(&input, turns_camera);
        self.input.pointer = if is_held_back {
            None
        } else {
            self.find_pointer(&input)
        };
        input
    }

    /// The look input that waits for the next tick turns the drawn view already.
    pub(super) fn put_input_into_drawn_camera(&mut self, frame: &InputFrame, alpha: f64) {
        let mut pending_look = Vec2::ZERO;
        if alpha < 1.0 && !self.locks_player_input() {
            let mut look = frame.clone();
            look.look_delta = self.input.waiting.look_delta;
            look.delta_sec = (self.config.tick_sec() * alpha) as f32;
            if alpha <= 0.0 {
                look.gamepad = None;
            }
            let bindings = self.world.tuning::<InputBindingsParams>();
            pending_look = bindings.look_delta(self.input_context(), &look);
        }
        self.world.set_resource(DrawnCameraInput {
            pending_look,
            free_fly_moves_per_frame: false,
        });
    }

    fn update_input_prompts(&mut self) {
        let source = PromptSource {
            device: self.input.device,
            family: self.platform.gamepad_family(),
            context: self.input_context(),
            bindings_revision: self.world.tuning_revision::<InputBindingsParams>(),
            images_revision: self.world.tuning_revision::<InputPromptParams>(),
        };
        let is_shown = self.world.resource::<InputPrompts>().is_some();
        if is_shown && self.input.prompts_made_for == Some(source) {
            return;
        }
        let PromptSource { device, family, .. } = source;
        let action_images = resolve_action_images(
            self.world.tuning::<InputBindingsParams>(),
            source.context,
            self.world.tuning::<InputPromptParams>(),
            device,
            family,
        );
        self.world.set_resource(InputPrompts {
            device,
            family,
            action_images,
        });
        self.input.prompts_made_for = Some(source);
    }

    /// `frame` holds what is down; what changed since the last tick goes into the first tick of the frame.
    pub(super) fn read_player_inputs(
        &mut self,
        frame: &mut InputFrame,
        is_first_tick: bool,
    ) -> PlayerInputs {
        if is_first_tick {
            self.input.waiting.move_into(frame);
        } else {
            frame.clear_key_changes();
            frame.scroll_delta = 0.0;
            frame.look_delta = Vec2::ZERO;
        }
        frame.tick = self.simulation.tick;
        frame.delta_sec = self.config.tick_sec() as f32;

        let players = Players::of(&self.world);
        let bindings = self.world.tuning::<InputBindingsParams>();
        let revision = self.world.tuning_revision::<InputBindingsParams>();
        let mut inputs = PlayerInputs::default();
        for slot in 0..self.local_players {
            let place = slot as usize;
            let mut own = if self.local_players > 1 {
                frame.for_local_player(place)
            } else {
                frame.clone()
            };
            if slot > 0 {
                own.look_delta = Vec2::ZERO;
            }
            let context = players.input_context_of(slot);
            let pointer = self.input.pointer.filter(|_| slot == 0);
            let mut actions =
                self.input.actions[place].resolve(bindings, revision, context, &own, pointer);
            clear_negative_zeros(&mut actions);
            inputs.slots[place] = actions;
        }
        inputs
    }
}
