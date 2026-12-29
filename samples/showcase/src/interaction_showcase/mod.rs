//! What a player uses with their hands: doors, drawers and shutters, keys and memos.

pub mod doors;
pub mod keys;
pub mod keys_view_model;
pub mod memos;
pub mod memos_view_model;
pub mod sliding_parts;

use plana_gameplay::game::{GameSystems, GameTypes};

/// Of what does something of its own when it is used: speakers and the buttons of the stage.
pub const PRESS: &str = "press";

pub fn register_types(types: &mut GameTypes) {
    types.interaction_action(PRESS);
    keys::register_types(types);
    keys_view_model::register_types(types);
    doors::register_types(types);
    sliding_parts::register_types(types);
    memos::register_types(types);
    memos_view_model::register_types(types);
}

pub fn add_systems(systems: &mut GameSystems) {
    keys::add_systems(systems);
    doors::add_systems(systems);
    sliding_parts::add_systems(systems);
    memos::add_systems(systems);
}
