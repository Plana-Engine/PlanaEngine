//! A game of about two minutes: find the keys, get past the chaser and leave the building for the next scene.

pub mod exits;
pub mod run;
pub mod run_view_model;

use plana_gameplay::game::{GameSystems, GameTypes};

pub fn register_types(types: &mut GameTypes) {
    exits::register_types(types);
    run::register_types(types);
    run_view_model::register_types(types);
}

pub fn add_systems(systems: &mut GameSystems) {
    exits::add_systems(systems);
    run::add_systems(systems);
}
