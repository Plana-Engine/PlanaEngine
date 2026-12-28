//! What a player uses with their hands: doors, drawers and shutters, keys and memos.

pub mod doors;
pub mod keys;
pub mod memos;
pub mod sliding_parts;

use plana_gameplay::game::{GameSystems, GameTypes};

pub fn register_types(types: &mut GameTypes) {
    keys::register_types(types);
    doors::register_types(types);
    sliding_parts::register_types(types);
    memos::register_types(types);
}

pub fn add_systems(systems: &mut GameSystems) {
    keys::add_systems(systems);
    doors::add_systems(systems);
    sliding_parts::add_systems(systems);
    memos::add_systems(systems);
}
