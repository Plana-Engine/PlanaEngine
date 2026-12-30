//! An enemy that patrols, sees, hears, chases and searches, and the wardrobes in which a player hides from it.

pub mod chaser;
pub mod chaser_arrival;
pub mod hiding;
pub mod noises;
pub mod restart_after_catch;
pub mod thoughts;
pub mod thoughts_view_model;

use plana_gameplay::game::{GameSystems, GameTypes};

pub fn register_types(types: &mut GameTypes) {
    chaser::register_types(types);
    chaser_arrival::register_types(types);
    noises::register_types(types);
    hiding::register_types(types);
    thoughts::register_types(types);
    thoughts_view_model::register_types(types);
}

pub fn add_systems(systems: &mut GameSystems) {
    chaser::add_systems(systems);
    chaser_arrival::add_systems(systems);
    restart_after_catch::add_systems(systems);
    noises::add_systems(systems);
    hiding::add_systems(systems);
    thoughts::add_systems(systems);
}
