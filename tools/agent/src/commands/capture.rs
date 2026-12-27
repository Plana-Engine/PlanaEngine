//! Reading what a picture or a video was taken of, and going back to it.

use plana_core::bail;
use plana_core::error::{Error, Result, ResultContext};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{Vec3, WorldPosition};
use plana_core::reflect::{FieldFilter, FieldValue as _, Reflect};
use plana_core::uuid::Uuid;
use plana_platform::build_info::BuildInfo;
use plana_runtime::runtime::{CAPTURE_VERSION, FrameEnd, Runtime};
use plana_world::components::{Camera, SequencePlayRequest, SequencePlayer, SequencePlayerRuntime};
use plana_world::entity::EntityId;
use plana_world::world::World;
use plana_world::world_systems::choose_active_camera;

use super::paths::find_readable_file;
use crate::EditorCommands;
use crate::capture_metadata::{read_capture_metadata, shorten_recording};
use crate::command::EditorCommand;
use crate::unsaved::WorkLostBy;

pub fn commands() -> Vec<EditorCommand> {
    vec![
        EditorCommand::query(
            "capture_read",
            "Read the reproduction info inside an engine capture PNG (render_capture, the PrtScr key or the Editor's \
             capture button): build commit/config, scene, Frame/SimTick, camera Transform/Camera, timeline times, \
             engine and render Tuning (ToneMapper, VisualizationMode, ...). A recording (render_record or the \
             Editor's record button) also has the input, the log and, every tenth of a second, the camera, the game \
             time, the frame time and where the moving entities were: start here when a person shows a bug in a video, then AtSec for \
             the moment it happens and replay_play for the same play again. Path is a logical VFS path such as \
             'capture/<name>.png'",
            read,
        ),
        EditorCommand::control(
            "capture_restore",
            "Put the view of an engine capture PNG back: loads its scene (LoadScene=false keeps the loaded one), \
             applies its engine and render Tuning, seeks its sequences to the captured time (paused) and moves the \
             camera there; then render_capture shows the same view. Live only (never saved by scene_save). Physics \
             and SpringBone state are not restored, and live material_patch / unsaved entity edits are only reported \
             in warnings. A picture taken through the Editor's own camera needs render_capture with View = DrawnView \
             of the reply. Check SameCommit and SameConfig in the reply before comparing pixels",
            restore,
        ),
    ]
}

#[derive(Clone, Debug, Reflect)]
struct Read {
    /// A capture PNG or a recording's .mp4 or .png, e.g. 'capture/<name>.png'
    #[field(required)]
    path: String,
    /// Recordings only: the moment this many seconds into the video (default: its end)
    #[field(at_least = 0.0)]
    at_sec: Option<f64>,
}

fn read(commands: &EditorCommands, params: Read) -> Result<Json> {
    let mut metadata = read_capture_metadata(commands.runtime(), &params.path, params.at_sec)?;
    shorten_recording(&mut metadata);
    Ok(json_object! { "Metadata": metadata })
}

#[derive(Clone, Debug, Reflect)]
struct Restore {
    /// A capture PNG or a recording's .mp4 or .png, e.g. 'capture/<name>.png'
    #[field(required)]
    path: String,
    /// Recordings only: the moment this many seconds into the video (default: its end)
    #[field(at_least = 0.0)]
    at_sec: Option<f64>,
    /// false keeps the scene that is already loaded
    #[field(default = true)]
    load_scene: bool,
}

fn restore(commands: &mut EditorCommands, params: Restore) -> Result<Json> {
    let metadata = read_capture_metadata(commands.runtime(), &params.path, params.at_sec)?;
    check_version(&metadata)?;
    // Older captures say "" for a scene without a file.
    let scene = metadata
        .get("Scene")
        .as_str()
        .filter(|scene| !scene.is_empty());
    let scene_to_load = scene.filter(|_| params.load_scene);
    if let Some(scene) = scene_to_load {
        find_readable_file(commands.runtime(), scene).map_err(|error| {
            let way_out = "pass LoadScene=false to restore onto the scene that is already loaded";
            Error::new(error.code, format!("{}; {way_out}", error.message))
        })?;
        commands.check_no_work_lost(WorkLostBy::OpeningAnotherScene)?;
        commands.runtime_mut().load_scene(scene)?;
    }

    let mut warnings = Vec::new();
    restore_tunings(
        commands.runtime_mut(),
        metadata.get("Tuning"),
        &mut warnings,
    );
    let world = &mut commands.runtime_mut().world;
    let players = seek_sequences(world, metadata.get("Sequences"), &mut warnings);
    let frames_stepped = step_until_clips_loaded(commands, &players)?;
    warn_of_missing_clips(&commands.runtime().world, &players, &mut warnings);
    let captured_camera = metadata.get("Camera");
    let camera = if captured_camera.is_object() {
        restore_camera(commands.runtime_mut(), captured_camera, &mut warnings)?
    } else {
        None
    };
    warn_of_what_is_not_restored(&metadata, &mut warnings);

    let runtime = commands.runtime();
    let camera_uuid = camera.and_then(|camera| runtime.world.entities().uuid(camera));
    let build = BuildInfo::read();
    let captured_build = metadata.get("Build");
    let tick_hz = metadata.get("FixedTickHz").as_u32();
    let mut answer = json_object! {
        "CameraRestored": camera.is_some(),
        "CameraUuid": camera_uuid.map(|uuid| uuid.to_string()),
        "SequencesSeeked": players.len(),
        "FramesStepped": frames_stepped,
        "Warnings": warnings,
        "Scene": scene,
        "SceneLoaded": scene_to_load.is_some(),
        "CapturedBuild": captured_build.clone(),
        "SameCommit": captured_build.get("Commit").as_str() == Some(&build.commit),
        "SameConfig": captured_build.get("Config").as_str() == Some(build.config),
        "SameTickRate": tick_hz == Some(runtime.config().tick_hz),
        "CurrentBuild": json_object! {
            "Commit": build.commit,
            "Dirty": build.dirty,
            "Config": build.config,
        },
    };
    if let Some(view) = drawn_view(metadata.get("DrawnCamera")) {
        answer.set("DrawnView", view);
    }
    Ok(answer)
}

fn check_version(metadata: &Json) -> Result<()> {
    match metadata.get("Version").as_i64() {
        Some(CAPTURE_VERSION) => Ok(()),
        Some(version) => bail!(
            "capture metadata version {version} is not supported (this build reads {CAPTURE_VERSION})"
        ),
        None => bail!("capture metadata must be an object with an integer 'Version'"),
    }
}

fn restore_tunings(runtime: &mut Runtime, captured: &Json, warnings: &mut Vec<String>) {
    let names: Vec<_> = runtime
        .world
        .tunings()
        .iter()
        .map(|slot| slot.name)
        .collect();
    for name in names {
        let Some(values) = captured.find(name) else {
            continue;
        };
        if let Err(error) = runtime.patch_tuning(name, values) {
            warnings.push(format!("{name} tuning not restored: {}", error.message));
        }
    }
}

/// Returns the players that were asked to show their captured time.
fn seek_sequences(
    world: &mut World,
    sequences: &Json,
    warnings: &mut Vec<String>,
) -> Vec<EntityId> {
    let mut players = Vec::new();
    for sequence in sequences.elements() {
        let uuid = Uuid::parse(sequence.str_or("Uuid", ""));
        let (Some(uuid), Some(time_sec)) = (uuid, sequence.get("TimeSec").as_f32()) else {
            warnings.push("skipped a malformed sequences entry".to_owned());
            continue;
        };
        let player = world.entities().find_by_uuid(uuid);
        let Some(player) = player.filter(|&player| world.get::<SequencePlayer>(player).is_some())
        else {
            warnings.push(format!("sequence player {uuid} is not in the loaded scene"));
            continue;
        };
        let target = world.entities().make_ref(player);
        world.send_request(SequencePlayRequest {
            target,
            time_sec: Some(time_sec.max(0.0)),
            paused: true,
        });
        players.push(player);
    }
    players
}

/// Returns how many frames it took.
fn step_until_clips_loaded(commands: &mut EditorCommands, players: &[EntityId]) -> Result<u32> {
    const MAX_FRAMES: u32 = 120;
    if players.is_empty() {
        return Ok(0);
    }
    for frames in 1..=MAX_FRAMES {
        let end = commands.step_frame();
        if end.context("waiting for the sequence clips")? == FrameEnd::Quit {
            return Ok(frames - 1);
        }
        let world = &commands.runtime().world;
        let runs = players
            .iter()
            .filter_map(|&player| world.get::<SequencePlayerRuntime>(player));
        if !runs.into_iter().any(|run| run.clips_loading) {
            return Ok(frames);
        }
    }
    Ok(MAX_FRAMES)
}

fn warn_of_missing_clips(world: &World, players: &[EntityId], warnings: &mut Vec<String>) {
    let without_clip = players.iter().filter(|&&player| {
        let run = world.get::<SequencePlayerRuntime>(player);
        run.is_some_and(|run| !run.clips_ready)
    });
    let uuids = without_clip.filter_map(|&player| world.entities().uuid(player));
    warnings.extend(
        uuids.map(|uuid| format!("sequence player {uuid} plays without a clip that did not load")),
    );
}

/// Returns the camera that now looks as the captured one did.
fn restore_camera(
    runtime: &mut Runtime,
    captured: &Json,
    warnings: &mut Vec<String>,
) -> Result<Option<EntityId>> {
    let world = &runtime.world;
    let same = Uuid::parse(captured.str_or("Uuid", ""))
        .and_then(|uuid| world.entities().find_by_uuid(uuid))
        .filter(|&camera| world.get::<Camera>(camera).is_some());
    let camera = same.or_else(|| {
        warnings.push(
            "captured camera is not in the loaded scene; moved the active camera instead"
                .to_owned(),
        );
        choose_active_camera(world).entity
    });
    let Some(camera) = camera else {
        warnings.push("the loaded scene has no camera; camera not restored".to_owned());
        return Ok(None);
    };
    let components = captured.get("Components");
    if !components.is_object() {
        return Ok(None);
    }
    runtime
        .edit_components(camera, components, FieldFilter::All)
        .context("Camera")?;
    Ok(Some(camera))
}

fn warn_of_what_is_not_restored(metadata: &Json, warnings: &mut Vec<String>) {
    if let Some(view) = metadata.find("View") {
        warnings.push(format!(
            "captured from a chosen view, not the camera; pass this View to render_capture: {}",
            view.to_compact_text()
        ));
    }
    let has_any = |key| metadata.get(key).as_u64().unwrap_or_default() > 0;
    if has_any("UnsavedSceneEditEntities") {
        warnings.push(
            "the capture had unsaved scene edits that the scene file does not hold".to_owned(),
        );
    }
    if has_any("MaterialOverrides") {
        warnings.push(
            "the capture had live material overrides (material_patch) that are not restored"
                .to_owned(),
        );
    }
}

/// The view as render_capture takes it.
fn drawn_view(camera: &Json) -> Option<Json> {
    let position = camera.get("Position");
    let from = WorldPosition::from_json(position, FieldFilter::All).ok()?;
    let forward = Vec3::from_json(camera.get("Forward"), FieldFilter::All).ok()?;
    Some(json_object! {
        "Position": position.clone(),
        "LookAt": from.translated(forward).to_json(FieldFilter::All),
    })
}
