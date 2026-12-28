//! A winter marsh where feet, bodies and the weather change the ground.

pub mod goal_areas;
pub mod weather_cycle;

use plana_gameplay::game::{GameSystems, GameTypes};

pub fn register_types(types: &mut GameTypes) {
    goal_areas::register_types(types);
    weather_cycle::register_types(types);
}

pub fn add_systems(systems: &mut GameSystems) {
    goal_areas::add_systems(systems);
    weather_cycle::add_systems(systems);
}
