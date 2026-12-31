use std::time::Duration;

use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reflect::{NamedEnum, Reflect};
use plana_runtime::runtime::{DrawingCost, DrawnThing, GroupCost};
use plana_world::world::World;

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
             output, and the memory used by the process and on the graphics card, there by what it is for. 'heap' \
             tells who holds the process memory, from samples of what was allocated since the first \
             question (ask right after the start to see all): by module and by function, with \
             what grew since perf_reset, so reset, let it grow, then ask twice some seconds apart to find a leak; \
             'core/heap_use.rs' is what these names \
             take themselves; the rest of 'process_mb' is the graphics driver, code and gaps, with how full the buffers are that all meshes share (a \
             mesh is not drawn once used and gaps reach the limit) and the largest meshes (max_systems of them). In a \
             multiplayer game also what this machine sent in the last second, by component. Start from the largest \
             number. Only the times of whole frames are always measured. The details begin with the first question and end \
             ten minutes after the last one, so call perf_reset first, let the game do what is slow, then ask",
            inspect,
        ),
        EditorCommand::control(
            "perf_reset",
            "Measure from now on with all details, and forget the maxima and the recent frames that perf_inspect showed",
            reset,
        ),
        EditorCommand::control(
            "perf_costs",
            "What each thing in the picture costs to draw: use it to choose what to optimise once perf_inspect shows \
             that drawing is slow. The same moment is drawn again and again with and without lights, effects, meshes \
             and materials; the game stands still for about max_sec and does not change. 'things' has the most \
             expensive first: gpu_ms is on the graphics card and cpu_ms on the thread that draws, each only where it \
             is more than 'least', below which it may be chance; 'passes' is where most of the GPU time is. An effect \
             counts with all that play it and with its lights, a mesh with all of its copies, a material with what \
             it costs more than a plain one; a FarMesh is a merged far part of the level. 'kinds' is everything of a \
             kind left out at once: a kind that costs much while 'things' has little of it is many small ones, so \
             have fewer. Costs overlap, and what stood behind a thing is drawn instead of it, so they do not add up \
             to the frame. 'unsplit' are groups that there was no time to split: raise max_sec. Not in here: the sun, \
             the sky, post processing and the UI, which are passes of perf_inspect, and what only movement causes: \
             while the camera moves a frame costs more than this 'frame'",
            measure_costs,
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

#[derive(Clone, Debug, Reflect)]
struct CostsParams {
    /// How many of the most expensive things to find
    #[field(default = 10, range(1.0, 100.0))]
    most: u32,
    /// Seconds that it may take; more finds smaller things in a large scene
    #[field(default = 20.0, range(1.0, 600.0))]
    max_sec: f32,
}

fn measure_costs(commands: &mut EditorCommands, params: CostsParams) -> Result<Json> {
    let time = Duration::from_secs_f32(params.max_sec);
    let runtime = commands.runtime_mut();
    let costs = runtime.measure_drawing_costs(params.most as usize, time)?;
    let world = &runtime.world;
    let things = costs.things.iter().map(|(thing, cost)| {
        let mut described = describe_thing(world, thing);
        add_cost(&mut described, cost, &costs.least);
        described
    });
    let kinds = costs
        .kinds
        .iter()
        .map(|group| describe_group(group, &costs.least));
    let mut answer = json_object! {
        "frame": json_object! {
            "gpu_ms": rounded(costs.whole.gpu_ms),
            "cpu_ms": rounded(costs.whole.cpu_ms),
        },
        "least": json_object! {
            "gpu_ms": rounded(costs.least.gpu_ms),
            "cpu_ms": rounded(costs.least.cpu_ms),
        },
        "things": things.collect::<Vec<_>>(),
        "kinds": kinds.collect::<Vec<_>>(),
    };
    if !costs.unsplit.is_empty() {
        const MOST_NAMES: usize = 3;
        let groups = costs.unsplit.iter().map(|group| {
            let mut described = describe_group(group, &costs.least);
            let names = group.things.iter().take(MOST_NAMES);
            let names = names.map(|thing| Json::from(thing.name.as_str()));
            described.set("first_names", names.collect::<Vec<_>>());
            described
        });
        answer.set("unsplit", groups.collect::<Vec<_>>());
    }
    Ok(answer)
}

fn rounded(ms: f64) -> f64 {
    (ms * 1000.0).round() / 1000.0
}

fn describe_group(group: &GroupCost, least: &DrawingCost) -> Json {
    let kind = group.things.first().map_or("", |thing| thing.kind.name());
    let mut described = json_object! { "kind": kind, "things": group.things.len() };
    add_cost(&mut described, &group.cost, least);
    described
}

fn describe_thing(world: &World, thing: &DrawnThing) -> Json {
    const MOST_ENTITIES: usize = 3;
    let entities = thing.entities.iter().take(MOST_ENTITIES);
    let entities = entities.filter_map(|&entity| {
        let uuid = world.entities().uuid(entity)?.to_string();
        Some(json_object! { "uuid": uuid, "name": world.name_of(entity) })
    });
    json_object! {
        "kind": thing.kind.name(),
        "name": thing.name.as_str(),
        "count": thing.count,
        "entities": entities.collect::<Vec<_>>(),
    }
}

fn add_cost(described: &mut Json, cost: &DrawingCost, least: &DrawingCost) {
    const MOST_PASSES: usize = 3;
    /// Of the whole cost.
    const LEAST_SHARE: f64 = 0.1;
    if cost.cpu_ms >= least.cpu_ms {
        described.set("cpu_ms", rounded(cost.cpu_ms));
    }
    if cost.gpu_ms < least.gpu_ms {
        return;
    }
    described.set("gpu_ms", rounded(cost.gpu_ms));
    let mut passes: Vec<_> = cost.passes.iter().collect();
    passes.retain(|pass| pass.ms > 0.0 && pass.ms >= cost.gpu_ms * LEAST_SHARE);
    passes.sort_by(|left, right| right.ms.total_cmp(&left.ms));
    let mut most = Json::object();
    for pass in passes.into_iter().take(MOST_PASSES) {
        most.set(pass.pass, rounded(pass.ms));
    }
    described.set("passes", most);
}
