//! Each file is one group of commands: their parameters, what they do, and a list of them.

#![expect(clippy::unnecessary_wraps, reason = "every command has the same shape")]

mod asset;
mod debug_draw;
mod engine;
mod entity;
mod history;
mod humanoid;
pub(crate) mod log;
mod material;
mod particle;
mod paths;
mod playtest;
mod replay;
mod scene;
mod simulation;
mod simulation_input;
mod tuning;
mod world;

use plana_world::world::World;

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
        history::commands(),
        asset::commands(),
        material::commands(),
        humanoid::commands(),
        particle::commands(),
        playtest::commands(),
        engine::commands(),
    ]
    .concat()
}
