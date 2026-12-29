//! Items the player picks up and the key ring that holds them; doors read the ring.

use plana_core::asset_path::SoundCuePath;
use plana_core::string_id::StringId;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::interaction::InteractionMessage;
use plana_gameplay::player::Players;
use plana_world::components::SoundPlayRequest;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::world::params::{MessageWriter, Messages, Sender};
use plana_world::world::{Commands, Entities};
use plana_world::{Component, Reflect, ViewModel};

use crate::play::PlayState;
use crate::play::hud::find_character;
use crate::play::messages::KeyPickedUpMessage;

pub const TAKE: &str = "take";

/// Showcase: an item that gives its key to the character that completes its take affordance, then disappears
#[derive(Clone, Debug, Reflect, Component)]
pub struct KeyPickup {
    pub key: StringId,
    pub pick_up_sound: Option<SoundCuePath>,
}

/// Showcase: keys a character carries, in pickup order; locked doors read it
#[derive(Clone, Debug, Reflect, Component)]
pub struct KeyRing {
    pub keys: Vec<StringId>,
}

impl KeyRing {
    pub fn has(&self, key: StringId) -> bool {
        self.keys.contains(&key)
    }
    pub fn add(&mut self, key: StringId) {
        if !self.has(key) {
            self.keys.push(key);
        }
    }
}

/// The key of the key's name in the string table.
pub fn key_text_key(key: StringId) -> String {
    format!("item.{key}")
}

/// Showcase: the keys that the player carries
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct KeyRingViewModel {
    pub keys: Vec<String>,
}

fn view_key_ring(players: Players, rings: Query<&KeyRing>) -> KeyRingViewModel {
    let ring = find_character(&players).and_then(|character| rings.get(character));
    let keys = ring.map(|ring| ring.keys.iter().map(|&key| key_text_key(key)).collect());
    KeyRingViewModel {
        keys: keys.unwrap_or_default(),
    }
}

fn pick_up_keys(
    entities: &Entities,
    interactions: Messages<InteractionMessage>,
    items: Query<&KeyPickup>,
    mut rings: Query<&mut KeyRing>,
    mut taken: MessageWriter<KeyPickedUpMessage>,
    mut sounds: Sender<SoundPlayRequest>,
    commands: Commands,
) {
    for interaction in interactions.iter() {
        if interaction.action.text() != TAKE {
            continue;
        }
        let Some(item) = entities.resolve(&interaction.target) else {
            continue;
        };
        let ring = entities.resolve(&interaction.interactor);
        let ring = ring.and_then(|character| rings.get_mut(character));
        let (Some(pickup), Some(ring)) = (items.get(item), ring) else {
            continue;
        };
        ring.add(pickup.key);
        taken.write(KeyPickedUpMessage {
            character: interaction.interactor,
            key: pickup.key,
        });
        if let Some(cue) = &pickup.pick_up_sound {
            sounds.send(SoundPlayRequest {
                cue: cue.clone(),
                emitter: Some(interaction.interactor),
                ..SoundPlayRequest::default()
            });
        }
        commands.despawn(item);
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<KeyPickup>();
    types.interaction_action(TAKE);
    types.component::<KeyRing>();
    types.view_model(view_key_ring);
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .during_state(PlayState::Playing)
        .add(SystemStage::Gameplay, pick_up_keys);
}
