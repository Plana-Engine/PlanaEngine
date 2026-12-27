//! Each file is one group of commands: their parameters, what they do, and a list of them.

mod debug_draw;
mod engine;
mod entity;
mod history;
pub(crate) mod log;
mod scene;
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
        history::commands(),
        engine::commands(),
    ]
    .concat()
}
