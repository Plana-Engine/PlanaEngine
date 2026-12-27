//! Each file is one group of commands: their parameters, what they do, and a list of them.

mod debug_draw;
mod engine;
pub(crate) mod log;

use plana_world::world::World;

use crate::command::EditorCommand;

/// `world` gives the names of the types that some schemas list.
pub(crate) fn list_commands(_world: &World) -> Vec<EditorCommand> {
    [log::commands(), debug_draw::commands(), engine::commands()].concat()
}
