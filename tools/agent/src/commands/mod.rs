//! Each file is one group of commands: their parameters, what they do, and a list of them.

#![expect(clippy::unnecessary_wraps, reason = "every command has the same shape")]

mod debug_draw;
mod engine;
mod entity;
mod history;
pub(crate) mod log;
mod performance;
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
        performance::commands(),
        history::commands(),
        engine::commands(),
    ]
    .concat()
}
