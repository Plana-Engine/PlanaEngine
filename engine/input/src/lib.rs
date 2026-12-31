//! Input actions, bindings and prompts for the player.

extern crate self as plana_input;

pub mod actions;
pub mod player_keys;
pub mod prompts;

pub use actions::{InputActions, InputAxes};

use std::collections::BTreeMap;

use crate::actions::InputBindingsParams;
use crate::prompts::{InputDeviceKind, InputPromptParams};
use plana_core::asset_path::UiImagePath;
use plana_core::input::GamepadFamily;
use plana_core::string_id::StringId;

use plana_world::Resource;
use plana_world::components::RuntimeKey;
use plana_world::world::resources::NoOne;
use plana_world::world::{Tuning, TuningOwner, World};

impl Resource for InputBindingsParams {
    const RESOURCE_NAME: &'static str = "input_bindings";
    type Key = NoOne;
}
impl Tuning for InputBindingsParams {}

impl Resource for InputPromptParams {
    const RESOURCE_NAME: &'static str = "input_prompts";
    type Key = NoOne;
}
impl Tuning for InputPromptParams {}

pub fn register_types(world: &mut World) {
    world.register_tuning::<InputBindingsParams>(TuningOwner::Game);
    world.register_tuning::<InputPromptParams>(TuningOwner::Game);
}

/// The image each input action shows for the device the player used last. The runtime rebuilds it when the device, the
/// gamepad family or one of the two tunings changes; the `InputPrompt` nodes of the UI show it.
#[derive(Clone, Debug, Default, Resource)]
#[resource(key = RuntimeKey)]
pub struct InputPrompts {
    pub device: InputDeviceKind,
    pub family: GamepadFamily,
    pub action_images: BTreeMap<StringId, UiImagePath>,
}
