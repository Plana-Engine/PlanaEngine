//! The keys that the player chose instead of the game's.

use std::borrow::Cow;

use plana_core::Reflect;
use plana_core::input::KeyCode;
use plana_core::string_id::StringId;

use crate::Resource;
use crate::components::RuntimeKey;
use crate::input::actions::{InputBindingsParams, InputKeyList};
use crate::input::prompts::InputDeviceKind;
use crate::world::{Request, World};

/// The keys the player chose for an action on one kind of device
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct ChosenKeys {
    /// Input context the action is in
    pub context: StringId,
    /// Input action, or move_forward, move_backward, move_left or move_right
    pub action: StringId,
    pub device: InputDeviceKind,
    pub keys: InputKeyList,
}

/// The keys the player chose instead of input_bindings (save://settings.json); change them with ControlSettingsRequest
#[derive(Clone, Debug, PartialEq, Reflect, Resource)]
#[resource(key = RuntimeKey)]
pub struct ControlSettings {
    #[field(read_only)]
    pub chosen: Vec<ChosenKeys>,
}

/// Gives an action the key the player chose, in place of its others on that device; an action that had the key takes the
/// old one. The runtime keeps it in save://settings.json
#[derive(Clone, Debug, Reflect)]
pub struct ControlSettingsRequest {
    /// Input context the action is looked up in first
    pub context: StringId,
    /// Input action, or move_forward, move_backward, move_left or move_right
    pub action: StringId,
    pub key: KeyCode,
}
impl Request for ControlSettingsRequest {}

impl ControlSettings {
    /// The game's bindings with the player's keys in them.
    pub fn apply(&self, game: &InputBindingsParams) -> InputBindingsParams {
        let mut bindings = game.clone();
        for chosen in &self.chosen {
            // A game may have dropped the action since.
            let context = bindings.contexts.get_mut(&chosen.context);
            if let Some(keys) = context.and_then(|context| context.keys_mut(chosen.action)) {
                keys.0
                    .retain(|key| InputDeviceKind::of(*key) != chosen.device);
                keys.0.extend(&chosen.keys.0);
            }
        }
        bindings
    }

    fn set(&mut self, chosen: ChosenKeys) {
        let is_same = |it: &ChosenKeys| {
            (it.context, it.action, it.device) == (chosen.context, chosen.action, chosen.device)
        };
        self.chosen.retain(|it| !is_same(it));
        self.chosen.push(chosen);
    }

    pub fn choose(&mut self, game: &InputBindingsParams, asked: &ControlSettingsRequest) {
        let bindings = self.apply(game);
        let key = asked.key;
        let device = InputDeviceKind::of(key);
        let Some((context, bound)) = bindings.find_context_of_keys(asked.context, asked.action)
        else {
            log::warn!("No input action '{}' takes a key", asked.action);
            return;
        };
        let keys_on_device = |action| -> Vec<KeyCode> {
            let keys = bound.keys(action).into_iter().flat_map(|keys| &keys.0);
            keys.copied()
                .filter(|key| InputDeviceKind::of(*key) == device)
                .collect()
        };
        let mut set = |action, keys| {
            self.set(ChosenKeys {
                context,
                action,
                device,
                keys: InputKeyList(keys),
            });
        };
        let before = keys_on_device(asked.action);
        // Without one to give in return, both keep the key.
        if let Some(&old) = before.first().filter(|_| !before.contains(&key)) {
            for action in bound.names_of_keys().filter(|it| *it != asked.action) {
                let mut keys = keys_on_device(action);
                if keys.contains(&key) {
                    keys.retain(|it| *it != old);
                    for it in &mut keys {
                        *it = if *it == key { old } else { *it };
                    }
                    set(action, keys);
                }
            }
        }
        set(asked.action, vec![key]);
    }
}

/// The bindings that the player's devices are read with.
pub fn bindings_in_use(world: &World) -> Cow<'_, InputBindingsParams> {
    let game = world.tuning::<InputBindingsParams>();
    match world.resource::<ControlSettings>() {
        Some(settings) if !settings.chosen.is_empty() => Cow::Owned(settings.apply(game)),
        _ => Cow::Borrowed(game),
    }
}
