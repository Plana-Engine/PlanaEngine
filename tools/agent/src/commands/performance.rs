use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::reflect::Reflect;

use crate::EditorCommands;
use crate::command::EditorCommand;

pub fn commands() -> Vec<EditorCommand> {
    vec![
        EditorCommand::query(
            "perf_inspect",
            "Where frame time goes; use it for 'slow', 'stutter' or 'fps'. Gives frame time average, max and \
             p50/p95/p99 of the recent frames, the slowest recent frame broken down into stages, its slowest systems \
             and its sections (named steps of engine code, 'within' the one they ran in; a stage also counts the \
             engine code that ran before it; 'ran_ms' is how long the thread really ran, so the rest is waiting, null \
             when only the section around it knows; 'waited_for' names the work of another thread that it waited \
             for, or the part of it that took longest), the systems and the sections with the most total time (max_systems of each, default 5, 0 = all), \
             per-stage CPU time, long frames, how busy the worker threads were in the last frames, on average over all threads of a pool, and how \
             much work waits for one, how long the graphics card had nothing to do before its last measured frame, the audio \
             output, and the memory used by the process and on the graphics card, there by what it is for (compare \
             two answers some minutes apart to find a leak), with how full the buffers are that all meshes share (a \
             mesh is not drawn once used and gaps reach the limit) and the largest meshes (max_systems of them). In a \
             multiplayer game also what this machine sent in the last second, by component. Start from the largest \
             number. perf_reset starts a new measuring window",
            inspect,
        ),
        EditorCommand::control(
            "perf_reset",
            "Clear the maxima and the recent frames that perf_inspect shows, to measure from now on",
            reset,
        ),
    ]
}

#[derive(Clone, Debug, Reflect)]
struct InspectParams {
    /// How many of the slowest systems, of the slowest sections and of the largest meshes to list; 0 is all
    #[field(default = 5)]
    max_systems: u32,
}

fn inspect(commands: &EditorCommands, params: InspectParams) -> Result<Json> {
    let most = match params.max_systems {
        0 => usize::MAX,
        most => most as usize,
    };
    Ok(commands.runtime().inspect_performance(most))
}

#[derive(Clone, Debug, Reflect)]
struct Nothing {}

fn reset(commands: &mut EditorCommands, _: Nothing) -> Result<Json> {
    commands.runtime_mut().reset_time_peaks();
    Ok(Json::object())
}
