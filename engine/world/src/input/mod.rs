//! The input devices of the platform layer as data of the world.

pub mod actions;
pub mod player_keys;
pub mod prompts;

use std::collections::BTreeMap;

use crate::input::actions::InputBindingsParams;
use crate::input::prompts::{InputDeviceKind, InputPromptParams};
use plana_core::asset_path::UiImagePath;
use plana_core::input::GamepadFamily;
use plana_core::string_id::StringId;

use crate::Resource;
use crate::components::RuntimeKey;
use crate::world::Tuning;
use crate::world::resources::NoOne;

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

/// The image each input action shows for the device the player used last. The runtime rebuilds it when the device, the
/// gamepad family or one of the two tunings changes; the `InputPrompt` nodes of the UI show it.
#[derive(Clone, Debug, Default, Resource)]
#[resource(key = RuntimeKey)]
pub struct InputPrompts {
    pub device: InputDeviceKind,
    pub family: GamepadFamily,
    pub action_images: BTreeMap<StringId, UiImagePath>,
}
