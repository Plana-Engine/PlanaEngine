use std::time::{Duration, Instant};

use log::info;
use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_core::input::InputFrame;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reflect::Reflect;
use plana_runtime::runtime::{FrameEnd, Runtime, SceneStage};
use plana_world::components::SequencePlayerRuntime;

use super::simulation_input::{SimulatedInput, StagedInputs, stage_inputs};
use crate::EditorCommands;
use crate::command::EditorCommand;
use crate::editor_commands::CommandOrigin;
use crate::entity_links::find_target;
use crate::unsaved::WorkLostBy;

pub fn commands() -> Vec<EditorCommand> {
    vec![
        EditorCommand::control(
            "sim_step",
            "Advance deterministic fixed-timestep simulation by N frames with optional per-frame inputs, then \
             optionally observe the result in the same call. Each inputs[] entry is one frame (repeat=N for N \
             frames); without frames it runs as many as inputs hold. An entry has: move_axis (left stick), look_delta (mouse), keys \
             (KeyCode names such as \"KeyW\", \"Space\", \"GamepadSouth\", \"MouseLeft\"), pointer ([x, y] pixels of \
             the game view, so a UI button is clicked with keys [\"MouseLeft\"] and pointer inside its NodeRuntime \
             box, then a frame with the same pointer and no key) and/or input action names (actions: [\"jump\"], \
             axes: {\"throttle\": 1.0}), resolved against the active input context, then Default, then other \
             contexts. Observe: {entities (uuids or names), query (world_query params), engine_state (part names), \
             input, capture}. While the simulation is paused (Editor), each frame advances one tick and the \
             simulation stays paused. Without a window only the last 8 frames are drawn: to measure the drawing, step one \
             frame at a time",
            step,
        ),
        EditorCommand::control(
            "sim_set_paused",
            "Pause the simulation or let it run, like Editor's Play / Pause (F8). sim_step advances a paused \
             simulation and leaves it paused. The game's own pause menu is separate",
            set_paused,
        ),
        EditorCommand::control(
            "sim_set_speed",
            "Set how fast the game plays for watching: 1 normal, below 1 slow motion (each tick advances less time), \
             above 1 fast forward (more ticks per frame). Range 0.05 to 4; sound plays only at 1. The person changes \
             it with Ctrl+- / Ctrl+= in Editor; set it back to 1 when you are done. Headless runs (deterministic \
             clock) keep one tick per sim_step frame and ignore fast forward",
            set_speed,
        ),
        EditorCommand::control(
            "sim_rewind",
            "Rewind the simulation to an earlier moment of this scene's play, like the timeline slider of Editor's \
             paused toolbar: time_sec is game seconds since the scene started running (engine_state runtime: \
             rewind.length_sec is the latest). The scene's start loads again and the recorded input replays up to that \
             moment, then the simulation pauses; unsaved scene edits stay unsaved. Later moments stay reachable until \
             a tick moves game time again (play or sim_step), which starts a new play from there",
            rewind,
        ),
        EditorCommand::control(
            "sim_stop",
            "End play like Editor's Stop: the world goes back to how it was when play started (the scene file play \
             started in, with every unsaved scene edit, those made while playing included) and the simulation pauses, \
             ready for editing. What the game itself changed (movement, spawns, health, game state) is gone; unsaved \
             edits stay unsaved (scene_save keeps them). Stopped is false when play had not started. It also ends a \
             sequence_preview",
            stop,
        ),
        EditorCommand::control(
            "sequence_preview",
            "Show one moment of a cutscene without starting the game, like dragging Editor's Timeline: the entity's \
             SequencePlayer goes to time_sec and its camera, animation and lights show that moment (render_capture to \
             see it); playing true lets it play on from there with its sound. Only while editing (sim_stop first). \
             Nothing else in the scene moves, and no save keeps what it moved. Hair starts from rest at every \
             jump. sim_stop ends it; so does starting play",
            preview_sequence,
        ),
    ]
}

/// What to report after stepping
#[derive(Clone, Debug, Reflect)]
struct Observe {
    /// Entities to inspect, by uuid or name
    entities: Vec<String>,
    /// engine_state part names
    engine_state: Vec<String>,
    /// world_query params
    #[field(default = Json::Null)]
    query: Json,
    input: bool,
    /// true, or render_capture params
    #[field(default = Json::Null)]
    capture: Json,
}

#[derive(Clone, Debug, Reflect)]
struct Step {
    /// Left out: as many as Inputs hold, at least 1
    #[field(range(0.0, 100_000.0))]
    frames: Option<u32>,
    /// The input of each frame, from the first
    inputs: Vec<SimulatedInput>,
    /// What to read after the last frame
    observe: Option<Observe>,
}

/// A rewind replays its ticks over several frames and pauses at their end by itself.
fn check_not_rewinding(runtime: &Runtime) -> Result<()> {
    if runtime.rewind_position().seeking {
        return Err(Error::refused(
            "a rewind is replaying its ticks; it pauses when it is done",
        ));
    }
    Ok(())
}

/// Tells whoever waits for many frames how far they are and what takes the time.
struct StepProgress {
    count: u32,
    began: Instant,
    /// The first frame loads and prepares what the others only use.
    first_done: Option<Instant>,
    last_told: Instant,
}

impl StepProgress {
    const EVERY: Duration = Duration::from_secs(5);

    fn start(runtime: &Runtime, count: u32) -> Self {
        let now = Instant::now();
        if runtime.has_graphics() && runtime.scene_load_progress().stage != SceneStage::Shown {
            info!(
                "sim_step: the first of {count} frames loads the scene's models and textures and prepares its shaders"
            );
        }
        Self {
            count,
            began: now,
            first_done: None,
            last_told: now,
        }
    }

    fn tell_if_due(&mut self, done: u32) {
        let now = Instant::now();
        if done == 0 {
            return;
        }
        let first_done = *self.first_done.get_or_insert(now);
        if now - self.last_told < Self::EVERY {
            return;
        }
        self.last_told = now;
        let count = self.count;
        let ran = (now - self.began).as_secs_f64();
        if done == 1 {
            info!("sim_step: 1 of {count} frames after {ran:.0} s");
            return;
        }
        let frame_sec = (now - first_done).as_secs_f64() / f64::from(done - 1);
        let left_sec = frame_sec * f64::from(count - done);
        info!(
            "sim_step: {done} of {count} frames after {ran:.0} s, about {left_sec:.0} s left ({:.0} ms a frame)",
            frame_sec * 1000.0
        );
    }
}

/// What is asked for is how it looks after the last frame. A few before it are drawn too, as wet ground and the like
/// take several pictures, and one in so many of the others, which keeps their particles and waves in small parts.
fn is_picture_needed(frames_left: u32) -> bool {
    const LAST_PICTURES: u32 = 8;
    const FRAMES_PER_PICTURE: u32 = 600;
    frames_left <= LAST_PICTURES || frames_left.is_multiple_of(FRAMES_PER_PICTURE)
}

/// Each input enters the engine with its own frame, so none is left waiting when the engine stops early.
fn run_frames(commands: &mut EditorCommands, count: u32, inputs: Vec<InputFrame>) -> Result<u32> {
    let mut inputs = inputs.into_iter();
    let mut progress = StepProgress::start(commands.runtime(), count);
    for frame in 0..count {
        progress.tell_if_due(frame);
        if let Some(input) = inputs.next() {
            commands.runtime_mut().platform().inject_game_input(input);
        }
        let end = if matches!(commands.origin(), CommandOrigin::Playtest) {
            commands.step_tick()
        } else if is_picture_needed(count - frame) {
            commands.step_frame()
        } else {
            commands.step_frame_without_picture()
        };
        let end = end.context(format!("frame {} of {count}", frame + 1))?;
        if end == FrameEnd::Quit {
            return Ok(frame);
        }
    }
    Ok(count)
}

fn value_or_error(result: Result<Json>) -> Json {
    result.unwrap_or_else(|error| json_object! { "error": error.message })
}

fn observe(commands: &mut EditorCommands, wanted: &Observe) -> Json {
    let source = commands.source().clone();
    let mut run =
        |name: &str, params: &Json| value_or_error(commands.invoke(name, params, &source));
    let mut seen = Json::object();
    if !wanted.entities.is_empty() {
        let entities = wanted.entities.iter().map(|asked| {
            let mut entity = run("entity_inspect", &json_object! { "uuid": asked });
            if entity.contains("error") {
                entity.set("query", asked);
            }
            entity
        });
        seen.set("entities", entities.collect::<Vec<_>>());
    }
    if !wanted.engine_state.is_empty() {
        let mut parts = Json::object();
        for part in &wanted.engine_state {
            let state = run("engine_state", &json_object! { "part": part });
            parts.set(part.as_str(), state);
        }
        seen.set("engine_state", parts);
    }
    if !wanted.query.is_null() {
        seen.set("query", run("world_query", &wanted.query));
    }
    match &wanted.capture {
        Json::Null | Json::Bool(false) => {}
        params if params.is_object() => seen.set("capture", run("render_capture", params)),
        _ => seen.set("capture", run("render_capture", &Json::object())),
    }
    if wanted.input {
        let input = commands.runtime().inspect_part("input");
        seen.set("input", input.unwrap_or_default());
    }
    seen
}

fn check_start(commands: &EditorCommands) -> Result<()> {
    commands.check_play_can_start()?;
    let runtime = commands.runtime();
    if !runtime.has_play_started() {
        runtime.validate_play_content(runtime.scene_path())?;
    }
    Ok(())
}

fn step(commands: &mut EditorCommands, params: Step) -> Result<Json> {
    check_not_rewinding(commands.runtime())?;
    check_start(commands)?;
    let StagedInputs {
        frames: inputs,
        action_contexts,
        axis_contexts,
    } = stage_inputs(&params.inputs, commands.runtime())?;
    let staged = inputs.len() as u32;
    let frames = params.frames.unwrap_or(staged.max(1));
    if staged > frames {
        bail!(
            "'inputs' hold {staged} frames but 'frames' is {frames}: leave 'frames' out to run them all"
        );
    }
    let paused = commands.runtime().is_paused();
    let first_tick = commands.runtime().tick();
    commands.runtime_mut().step_while_paused(frames);
    let executed = run_frames(commands, frames, inputs)?;
    if commands.is_stop_asked() {
        commands.runtime_mut().drop_pending_steps();
        return Err(Error::refused(format!(
            "the person stopped sim_step after {executed} of {frames} frames"
        )));
    }
    let runtime = commands.runtime();
    let mut answer = json_object! {
        "frames_requested": frames,
        "frames_executed": executed,
        "total_frames": runtime.stats().frames,
        "sim_ticks": runtime.tick(),
        "simulation_paused": paused,
        "game_paused": runtime.is_paused_by_game(),
    };
    if paused {
        // Another agent may step at the same time, or load a scene.
        let stepped = runtime.tick().saturating_sub(first_tick);
        answer.set("paused_ticks_stepped", stepped);
    }
    if !action_contexts.is_empty() || !axis_contexts.is_empty() {
        let resolved = json_object! { "actions": action_contexts, "axes": axis_contexts };
        answer.set("resolved_inputs", resolved);
    }
    if let Some(wanted) = &params.observe {
        answer.set("observe", observe(commands, wanted));
    }
    Ok(answer)
}

#[derive(Clone, Debug, Reflect)]
struct SetPaused {
    /// false lets it run
    #[field(required)]
    paused: bool,
}

fn set_paused(commands: &mut EditorCommands, params: SetPaused) -> Result<Json> {
    check_not_rewinding(commands.runtime())?;
    if !params.paused {
        check_start(commands)?;
    }
    let previous = commands.runtime().is_paused();
    commands.runtime_mut().set_paused(params.paused);
    Ok(json_object! { "paused": params.paused, "previous_paused": previous })
}

#[derive(Clone, Debug, Reflect)]
struct SetSpeed {
    /// 1 is normal speed
    #[field(required, range(0.05, 4.0))]
    speed: f64,
}

fn set_speed(commands: &mut EditorCommands, params: SetSpeed) -> Result<Json> {
    let runtime = commands.runtime_mut();
    let previous = runtime.play_speed();
    runtime.set_play_speed(params.speed);
    Ok(json_object! {
        "speed": runtime.play_speed(), "previous_speed": previous, "paused": runtime.is_paused(),
    })
}

/// Runs frames until it is done, but not for ever.
fn run_until(
    commands: &mut EditorCommands,
    most_frames: u32,
    what: &str,
    is_done: impl Fn(&Runtime) -> bool,
) -> Result<()> {
    for _ in 0..most_frames {
        if is_done(commands.runtime()) {
            break;
        }
        if commands.step_frame().context(what)? == FrameEnd::Quit {
            let message = format!("{what}: stopped before it was done");
            return Err(Error::new(ErrorCode::Cancelled, message));
        }
    }
    Ok(())
}

#[derive(Clone, Debug, Reflect)]
struct Rewind {
    /// Game seconds since the scene started running
    #[field(required, range(0.0, 3600.0))]
    time_sec: f64,
}

fn rewind(commands: &mut EditorCommands, params: Rewind) -> Result<Json> {
    const MOST_FRAMES: u32 = 100_000;
    let started = commands.runtime_mut().rewind_to(params.time_sec)?;
    run_until(
        commands,
        MOST_FRAMES,
        "the ticks of the rewind",
        |runtime| !runtime.rewind_position().seeking,
    )?;
    let runtime = commands.runtime();
    let position = runtime.rewind_position();
    Ok(json_object! {
        "time_sec": position.current_sec,
        "length_sec": position.length_sec,
        "simulation_paused": runtime.is_paused(),
        "warnings": started.warnings,
    })
}

#[derive(Clone, Debug, Reflect)]
struct Nothing {}

fn stop(commands: &mut EditorCommands, _: Nothing) -> Result<Json> {
    if commands.runtime().edits_of_left_scene().is_some() {
        commands.check_no_work_lost(WorkLostBy::LeavingOpenScene)?;
    }
    let Some(stopped) = commands.runtime_mut().stop_play()? else {
        return Ok(json_object! {
            "stopped": false,
            "reason": "play has not started: the scene is already being edited",
        });
    };
    let skipped = stopped.skipped_entities.iter().map(ToString::to_string);
    Ok(json_object! {
        "stopped": true,
        "scene_path": stopped.scene,
        "unsaved_scene_edit_entities": stopped.unsaved_entities,
        "discarded_edited_entities": stopped.discarded_entities,
        "skipped_edit_entities": skipped.collect::<Vec<_>>(),
    })
}

#[derive(Clone, Debug, Reflect)]
struct PreviewSequence {
    /// Entity with the SequencePlayer, by uuid or name
    #[field(required)]
    uuid: String,
    /// The moment to show, from the sequence's start
    #[field(range(0.0, 86_400.0))]
    time_sec: f64,
    /// true plays on from there
    playing: bool,
}

fn preview_sequence(commands: &mut EditorCommands, params: PreviewSequence) -> Result<Json> {
    const MOST_FRAMES: u32 = 600;
    let runtime = commands.runtime_mut();
    let entity = find_target(&runtime.world, &params.uuid)?;
    let player = runtime.world.entities().expect_uuid(entity);
    runtime.preview_sequence(player, Some(params.time_sec), params.playing)?;
    let find = move |runtime: &Runtime| runtime.world.entities().find_by_uuid(player);
    let is_shown = move |runtime: &Runtime| {
        let run =
            find(runtime).and_then(|entity| runtime.world.get::<SequencePlayerRuntime>(entity));
        run.is_some_and(|run| run.started && run.clips_ready)
    };
    // The next tick takes the jump, and clips may still load after it.
    run_until(commands, 1, "the sequence", |_| false)?;
    run_until(commands, MOST_FRAMES, "the sequence", is_shown)?;
    let runtime = commands.runtime();
    let Some(preview) = runtime.sequence_preview() else {
        return Err(Error::new(
            ErrorCode::Internal,
            "the scene loaded again, which ended the preview",
        ));
    };
    let sequence = find(runtime).and_then(|entity| runtime.describe_sequence(entity));
    Ok(json_object! {
        "time_sec": preview.time_sec,
        "length_sec": sequence.map_or(0.0, |sequence| sequence.length_sec),
        "playing": preview.playing,
        "clips_ready": is_shown(runtime),
    })
}
