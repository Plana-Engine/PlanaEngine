//! Each file is one group of commands: their parameters, what they do, and a list of them.

#![expect(clippy::unnecessary_wraps, reason = "every command has the same shape")]

mod asset;
mod capture;
mod capture_compare;
mod debug_draw;
mod engine;
mod entity;
mod history;
mod humanoid;
pub(crate) mod log;
mod material;
mod multiplayer;
mod particle;
pub(crate) mod paths;
mod performance;
mod playtest;
mod render;
mod replay;
mod scene;
mod simulation;
mod simulation_input;
mod tuning;
mod video;
mod world;

use plana_world::world::World;

pub(crate) use self::simulation_input::SimulatedInput;
use crate::command::EditorCommand;

/// `source` gives the names of the types that some schemas list.
pub(crate) fn list_commands(source: &World) -> Vec<EditorCommand> {
    [
        log::commands(),
        debug_draw::commands(),
        world::commands(source),
        entity::commands(source),
        scene::commands(),
        tuning::commands(),
        simulation::commands(),
        replay::commands(),
        multiplayer::commands(),
        performance::commands(),
        history::commands(),
        asset::commands(),
        material::commands(),
        humanoid::commands(),
        particle::commands(),
        playtest::commands(),
        render::commands(),
        capture::commands(),
        capture_compare::commands(),
        video::commands(),
        engine::commands(),
    ]
    .concat()
}
