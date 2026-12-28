use log::info;
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reflect::Reflect;

use crate::EditorCommands;
use crate::command::EditorCommand;
use crate::editor_commands::RebuildRestart;
use crate::unsaved::WorkLostBy;

pub fn commands() -> Vec<EditorCommand> {
    vec![
        EditorCommand::control(
            "engine_quit",
            "Quit the running engine: its window closes and the process exits after this reply, so every later tool \
             call fails until the user starts the engine again. Unsaved edits are lost, but an agent is refused while \
             a person has some in the Editor. Quit only when the user asks or at the end of a headless batch job; to \
             restart the scene use scene_reload instead",
            quit,
        ),
        EditorCommand::control(
            "engine_rebuild_restart",
            "After changing Rust code: when your reply ends, the engine builds while the game goes on. When only game \
             code changed, the running engine swaps it in; when engine code changed, the engine restarts. Either way \
             the game goes on where it was (every entity, field and running state, the pause and the unsaved scene \
             changes), and a message brings the build result, what the new build could not take back (a removed or \
             retyped field) and the times taken. A failed build changes nothing in the running game and the message \
             has the compiler errors. Fresh: true restarts and starts the scene from its file instead. Works only from \
             the Editor AI chat",
            rebuild_restart,
        ),
    ]
}

#[derive(Clone, Debug, Reflect)]
struct Quit {}

fn quit(commands: &mut EditorCommands, _: Quit) -> Result<Json> {
    commands.check_no_work_lost(WorkLostBy::Quitting)?;
    commands.request_quit();
    info!("Received engine_quit request");
    Ok(json_object! { "quitting": true })
}

#[derive(Clone, Debug, Reflect)]
struct Rebuild {
    /// Start the scene from its file instead of where the game was
    fresh: bool,
}

fn rebuild_restart(commands: &mut EditorCommands, params: Rebuild) -> Result<Json> {
    let (restart, next) = if params.fresh {
        (
            RebuildRestart::Fresh,
            "End your reply now. When it ends the engine rebuilds, restarts, starts the scene again from its file and \
             sends you a message with the build result.",
        )
    } else {
        (
            RebuildRestart::GoOn,
            "End your reply now. When it ends the engine rebuilds, goes on where the game was and sends you a message \
             with the build result and what did not carry over.",
        )
    };
    commands.request_rebuild_restart(restart)?;
    info!("Received engine_rebuild_restart request ({restart:?})");
    Ok(json_object! { "restart_scheduled": true, "next": next })
}
