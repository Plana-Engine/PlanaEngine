use log::info;
use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_core::files::Files;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reflect::Reflect;
use plana_platform::disk::local_time_stamp_for_file_name;
use plana_runtime::runtime::{FrameEnd, Runtime};

use crate::EditorCommands;
use crate::capture_metadata::read_capture_metadata;
use crate::command::EditorCommand;
use crate::unsaved::WorkLostBy;
use crate::world_editor::refused;

pub fn commands() -> Vec<EditorCommand> {
    vec![
        EditorCommand::control(
            "replay_save",
            "Save the input the engine recorded since the scene last started (load, reload or replay; up to an hour) \
             as a .replay.json file, with the start state (scene with its unsaved changes, tuning) and the current \
             simulation state hash as the expected end. Use it when the person says something just looked wrong, then \
             replay_play it to see it again. 'path' is a logical path ending in .replay.json (default \
             capture/replays/replay_<time>.replay.json)",
            save,
        ),
        EditorCommand::control(
            "replay_play",
            "Replay a .replay.json file or the play inside a recording (.mp4 or .png of render_record or the Editor's \
             record button; sim_rewind with a time_sec of capture_read then shows any moment of it with every entity's \
             state): restore its start state (unsaved scene edits as in scene_reload) and feed its recorded input \
             tick by tick instead of live input. watch_last_sec: run everything before the last N seconds fast and play \
             those at the play speed (default: play all). run_to_end: run the whole replay inside this call (no \
             watching) and return the result. At the end the simulation pauses on the last recorded tick; \
             replay_inspect says whether the state matches the recording (same build and platform only)",
            play,
        ),
        EditorCommand::query(
            "replay_inspect",
            "Replay progress and result (phase idle / playing / finished / stopped, tick, matches with expected and \
             actual state hash; where it does not match, different_fields and the first of them in Differences: \
             entity, field, recorded and replayed value) and what is being recorded now (start tick, ticks, changes a replay would not repeat)",
            inspect,
        ),
        EditorCommand::control(
            "replay_stop",
            "Stop a running replay; live input drives the game again from the current state",
            stop,
        ),
    ]
}

fn pick_path(runtime: &Runtime) -> String {
    let stamp = local_time_stamp_for_file_name();
    let paths = (1..).map(|number| match number {
        1 => format!("capture/replays/replay_{stamp}.replay.json"),
        _ => format!("capture/replays/replay_{stamp}_{number}.replay.json"),
    });
    let is_free = |path: &String| !runtime.files().exists(path);
    paths.into_iter().find(is_free).unwrap_or_default()
}

#[derive(Clone, Debug, Reflect)]
struct Save {
    /// Ends in .replay.json; empty picks capture/replays/replay_<time>.replay.json
    path: String,
}

fn save(commands: &mut EditorCommands, params: Save) -> Result<Json> {
    const SUFFIX: &str = ".replay.json";
    let runtime = commands.runtime();
    let path = if params.path.is_empty() {
        pick_path(runtime)
    } else {
        params.path
    };
    if !path.ends_with(SUFFIX) {
        bail!("'path' must end in {SUFFIX} (got '{path}')");
    }
    if runtime.files().resolve_mounted_write_path(&path).is_none() {
        return Err(refused(format!(
            "'{path}' is not inside a writable VFS mount; pass a logical path such as \
             'capture/replays/<name>.replay.json' (absolute and '..' paths are rejected)"
        )));
    }
    let replay = runtime.build_replay()?;
    let written = runtime.files().write(&path, &replay.to_canonical_text());
    written.context("input recording")?;
    let ticks = replay["tick_count"].as_u64().unwrap_or_default();
    let tick_sec = replay["fixed_timestep_sec"].as_f64().unwrap_or_default();
    info!("Saved {ticks} recorded ticks to '{path}'");
    Ok(json_object! {
        "path": path,
        "scene_path": replay["scene_path"].clone(),
        "start_tick": replay["start_tick"].clone(),
        "tick_count": ticks,
        "duration_sec": ticks as f64 * tick_sec,
        "end_state_hash": replay["end_state_hash"].clone(),
        "unreplayable_changes": replay["unreplayable_changes"].clone(),
        "truncated": replay["truncated"].as_bool().unwrap_or_default(),
    })
}

#[derive(Clone, Debug, Reflect)]
struct Play {
    /// The .replay.json, .mp4 or .png file
    #[field(required)]
    path: String,
    /// Left out: all of it; not with run_to_end
    #[field(at_least = 0.0)]
    watch_last_sec: Option<f64>,
    /// true returns once the replay has ended
    run_to_end: bool,
}

fn read_replay(runtime: &Runtime, path: &str) -> Result<Json> {
    if !path.ends_with(".mp4") && !path.ends_with(".png") {
        return runtime.files().read_json(path).context("replay");
    }
    let metadata = read_capture_metadata(runtime, path, None)?;
    let recording = &metadata["recording"];
    if let Some(replay) = recording.get("replay") {
        return Ok(replay.clone());
    }
    let reason = recording.str_or("no_replay", "it is a capture of one moment");
    let message = format!("'{path}' holds no play to repeat: {reason}");
    Err(Error::new(ErrorCode::NotFound, message))
}

fn play(commands: &mut EditorCommands, params: Play) -> Result<Json> {
    if params.run_to_end && params.watch_last_sec.is_some() {
        bail!("use either run_to_end (no watching) or watch_last_sec, not both");
    }
    let path = params.path;
    let files = commands.runtime().files();
    if files.find_mounted_loose_file(&path).is_none() {
        return Err(Error::new(
            ErrorCode::NotFound,
            format!(
                "'{path}' is not an existing file inside a VFS mount; pass the path replay_save returned, such as \
                 'capture/replays/<name>.replay.json'"
            ),
        ));
    }
    let recording = read_replay(commands.runtime(), &path)?;
    commands.check_no_work_lost(WorkLostBy::OpeningAnotherScene)?;
    let watch_last_sec = if params.run_to_end {
        Some(0.0)
    } else {
        params.watch_last_sec
    };
    let started = commands
        .runtime_mut()
        .start_replay(&recording, watch_last_sec)?;
    let mut answer = json_object! {
        "path": path,
        "tick_count": started.tick_count,
        "start_tick": started.start_tick,
        "watch_from_tick": started.watch_from_tick,
        "duration_sec": started.duration_sec,
        "warnings": started.warnings,
    };
    if params.run_to_end {
        for _ in 0..started.tick_count + 2 {
            let is_over = !commands.runtime().is_replaying();
            if is_over || commands.step_frame().context("replay")? == FrameEnd::Quit {
                break;
            }
        }
        answer.set("status", commands.runtime().inspect_replay());
    }
    Ok(answer)
}

#[derive(Clone, Debug, Reflect)]
struct Nothing {}

fn inspect(commands: &EditorCommands, _: Nothing) -> Result<Json> {
    Ok(commands.runtime().inspect_replay())
}

fn stop(commands: &mut EditorCommands, _: Nothing) -> Result<Json> {
    let was_playing = commands.runtime().is_replaying();
    commands.runtime_mut().stop_replay();
    Ok(json_object! { "stopped": was_playing })
}
