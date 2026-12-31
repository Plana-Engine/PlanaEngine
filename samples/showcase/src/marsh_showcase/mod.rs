//! A winter marsh where feet and bodies change the ground.

pub mod goal_areas;

use plana_gameplay::game::{GameSystems, GameTypes};

pub fn register_types(types: &mut GameTypes) {
    goal_areas::register_types(types);
}

pub fn add_systems(systems: &mut GameSystems) {
    goal_areas::add_systems(systems);
}
