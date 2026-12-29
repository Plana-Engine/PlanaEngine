use plana_core::input::GamepadFamily;
use plana_core::input::InputFrame;
use plana_core::math::Vec2;
use plana_core::string_id::StringId;
use plana_gameplay::camera_rig::DrawnCameraInput;
use plana_gameplay::player::{MAX_PLAYER_SLOTS, PlayerInputs, Players};
use plana_gameplay::player_character_input::ListenedInputs;
use plana_render_extract::FlightInput;
use plana_world::input::InputPrompts;
use plana_world::input::actions::{
    InputActionMap, InputBindingsParams, PointerState, ResolvedInputActions,
};
use plana_world::input::player_keys::{ControlSettings, bindings_in_use};
use plana_world::input::prompts::{
    InputDeviceKind, InputPromptParams, resolve_action_images, resolve_input_device,
};

use super::Runtime;
use super::frame::FrameSpan;
use crate::input_log::clear_negative_zeros;
use crate::sequences::SequenceService;

/// What the prompts on the screen were last made for.
#[derive(PartialEq)]
struct PromptSource {
    device: InputDeviceKind,
    family: GamepadFamily,
    context: StringId,
    bindings_revision: u64,
    controls: ControlSettings,
    images_revision: u64,
}

/// Who takes what a person does with the devices.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum InputOwner {
    /// A click into the game locks the mouse where the camera turns with it.
    #[default]
    Game,
    /// The game, whose mouse is locked without a click: it was started or clicked in the Editor.
    GameInEditor,
    /// The windows of the Editor. Injected input for the game still plays it.
    Tools,
}

#[derive(Default)]
pub(super) struct InputReader {
    pub owner: InputOwner,
    actions: [InputActionMap; MAX_PLAYER_SLOTS],
    /// What frames without a tick saw, for the next tick.
    waiting: WaitingInput,
    pointer: Option<PointerState>,
    device: InputDeviceKind,
    prompts_made_for: Option<PromptSource>,
    /// Sent by code instead of a person, for the next tick.
    submitted: [Option<ResolvedInputActions>; MAX_PLAYER_SLOTS],
}

#[derive(Default)]
struct WaitingInput {
    key_changes: InputFrame,
    scroll_delta: f32,
    look_delta: Vec2,
    /// For a camera that flies by the ticks.
    flight_look_delta: Vec2,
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
        self.flight_look_delta = waiting.flight_look_delta;
        tick.clear_key_changes();
        tick.add_key_changes_of(&waiting.key_changes);
        tick.scroll_delta = waiting.scroll_delta;
        tick.look_delta = waiting.look_delta;
    }
}

impl Runtime {
    pub fn set_input_owner(&mut self, owner: InputOwner) {
        self.input.owner = owner;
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
    pub(super) fn read_frame_input(&mut self, devices: &InputFrame, span: FrameSpan) -> InputFrame {
        let mut input = self.platform.take_game_input(devices);
        self.input.device = resolve_input_device(&input, self.input.device);
        self.update_input_prompts();
        self.show_or_hide_pointer();
        self.give_input_to_ui(&mut input, span);
        if self.viewer_camera().enabled {
            self.take_viewer_input(&mut input, devices, span);
        } else {
            self.take_player_input(&mut input, span);
        }
        self.input.pointer = self.find_pointer(&input);
        input
    }

    pub(super) fn input_is_for_tools(&self, frame: &InputFrame) -> bool {
        self.input.owner == InputOwner::Tools && !frame.for_game
    }

    /// The game gets nothing of this frame.
    pub(super) fn keeps_input_from_game(&self, frame: &InputFrame, span: FrameSpan) -> bool {
        self.input_is_for_tools(frame) || (self.is_scene_loading(span) && !frame.for_game)
    }

    fn take_player_input(&mut self, input: &mut InputFrame, span: FrameSpan) {
        let is_kept = self.keeps_input_from_game(input, span);
        if is_kept {
            input.clear_controls();
            self.input.forget_waiting();
        }
        // The frame whose click locks the mouse also holds the pointer's way to that click.
        let was_locked = self.platform.is_mouse_locked();
        self.update_mouse_lock(input);
        self.hide_keys_of_ui(input);
        self.world.update_active_camera();
        let turns_camera = input.injected || (was_locked && self.platform.is_mouse_locked());
        self.input.waiting.add(input, turns_camera && !is_kept);
        if !is_kept {
            self.fly_in_frame(input, span);
        }
    }

    /// The devices fly the viewer camera; what is injected still plays the game.
    fn take_viewer_input(&mut self, input: &mut InputFrame, devices: &InputFrame, span: FrameSpan) {
        self.lock_mouse_in_flight(devices);
        self.world.update_active_camera();
        if self.input.owner != InputOwner::Tools {
            self.fly_in_frame(devices, span);
        }
        if input.injected {
            self.input.waiting.add(input, true);
        } else {
            input.clear_controls();
            self.input.forget_waiting();
        }
    }

    /// On a deterministic clock the next tick moves the camera, so the frames add up until then.
    fn fly_in_frame(&mut self, frame: &InputFrame, span: FrameSpan) {
        const LONGEST_SEC: f64 = 0.1;
        if !self.has_flying_camera() {
            self.input.waiting.flight_look_delta = Vec2::ZERO;
        } else if !span.deterministic {
            self.fly_camera(frame, span.sec.clamp(0.0, LONGEST_SEC));
        } else if FlightInput::is_looking(&bindings_in_use(&self.world), frame) {
            self.input.waiting.flight_look_delta += frame.look_delta;
        } else {
            self.input.waiting.flight_look_delta = Vec2::ZERO;
        }
    }

    fn fly_in_tick(&mut self, frame: &InputFrame) {
        let look_delta = std::mem::take(&mut self.input.waiting.flight_look_delta);
        if self.has_flying_camera() {
            let frame = InputFrame {
                look_delta,
                ..frame.clone()
            };
            self.fly_camera(&frame, self.config.tick_sec());
        }
    }

    /// The look input that waits for the next tick turns the drawn view already.
    pub(super) fn put_input_into_drawn_camera(
        &mut self,
        frame: &InputFrame,
        span: FrameSpan,
        alpha: f64,
    ) {
        let mut pending_look = Vec2::ZERO;
        if alpha < 1.0 && !self.locks_player_input() {
            let mut look = frame.clone();
            look.look_delta = self.input.waiting.look_delta;
            look.delta_sec = (self.config.tick_sec() * alpha) as f32;
            if alpha <= 0.0 {
                look.gamepad = None;
            }
            let listened = self.world.resource::<ListenedInputs>();
            if let Some(axis) = listened.and_then(|listened| listened.in_slot(0).look) {
                let bindings = bindings_in_use(&self.world);
                pending_look = bindings.axis_2d(self.input_context(), axis, &look);
            }
        }
        self.world.set_resource(DrawnCameraInput {
            pending_look,
            free_fly_moves_per_frame: !span.deterministic && self.input.owner != InputOwner::Tools,
        });
    }

    fn update_input_prompts(&mut self) {
        let source = PromptSource {
            device: self.input.device,
            family: self.platform.gamepad_family(),
            context: self.input_context(),
            bindings_revision: self.world.tuning_revision::<InputBindingsParams>(),
            controls: self.world.resource().cloned().unwrap_or_default(),
            images_revision: self.world.tuning_revision::<InputPromptParams>(),
        };
        let is_shown = self.world.resource::<InputPrompts>().is_some();
        if is_shown && self.input.prompts_made_for.as_ref() == Some(&source) {
            return;
        }
        let PromptSource { device, family, .. } = source;
        let action_images = resolve_action_images(
            &bindings_in_use(&self.world),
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
        span: FrameSpan,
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
        if span.deterministic {
            self.fly_in_tick(frame);
        }

        let players = Players::of(&self.world);
        let bindings = bindings_in_use(&self.world);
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
                self.input.actions[place].resolve(&bindings, revision, context, &own, pointer);
            clear_negative_zeros(&mut actions);
            inputs.slots[place] = actions;
        }
        inputs
    }
}
