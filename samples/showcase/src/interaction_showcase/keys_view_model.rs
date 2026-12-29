//! What a screen shows of the keys. The rules are in `keys`.

use plana_gameplay::game::GameTypes;
use plana_gameplay::player::Players;
use plana_world::query::Query;
use plana_world::{Reflect, ViewModel};

use crate::interaction_showcase::keys::{KeyRing, key_text_key};
use crate::play::hud::find_character;

/// Showcase: the keys that the player carries
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct KeyRingViewModel {
    pub keys: Vec<String>,
}

fn key_ring_view_model(players: Players, rings: Query<&KeyRing>) -> KeyRingViewModel {
    let ring = find_character(&players).and_then(|character| rings.get(character));
    let keys = ring.map(|ring| ring.keys.iter().map(|&key| key_text_key(key)).collect());
    KeyRingViewModel {
        keys: keys.unwrap_or_default(),
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.view_model(key_ring_view_model);
}
