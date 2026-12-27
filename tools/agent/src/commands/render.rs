//! Pictures and films of what the game shows.

use std::time::Duration;

use base64::Engine as _;
use base64::engine::general_purpose::STANDARD;
use plana_core::angle::Degrees;
use plana_core::asset_path::PrefabPath;
use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{DVec3, Quat, Vec3, WorldPosition};
use plana_core::reflect::{FieldFilter, FieldValue as _, Reflect};
use plana_core::uuid::Uuid;
use plana_platform::disk::path_text;
use plana_render::Picture;
use plana_render::settings::VisualizationMode;
use plana_render_extract::RenderTuning;
use plana_runtime::entity_bounds::{frame_bounds, measure_entities};
use plana_runtime::runtime::{FrameEnd, Runtime};
use plana_world::components::{GlobalTransform, Projection, ProjectionKind, Transform};
use plana_world::entity::EntityId;
use plana_world::prefab::{PendingSpawn, SpawnOptions};
use plana_world::world::World;
use plana_world::world_systems::choose_active_camera;

use super::paths::find_writable_capture_png;
use crate::EditorCommands;
use crate::command::EditorCommand;
use crate::entity_links::find_target;
use crate::image_sheet::{PixelRect, draw_part, filled_picture};
use crate::picture_file::{encode_png, save_png};
use crate::recorder::{RecordingOptions, show_cameras};
use crate::world_editor::refused;

pub fn commands() -> Vec<EditorCommand> {
    vec![
        EditorCommand::control(
            "render_capture",
            "Save what the window shows as a PNG: the scene and the game's UI, and in the Editor the whole window with \
             its panels. capture_compare shows what changed between two of them. Paths are logical VFS paths only: \
             write PNGs under 'capture/<name>.png' (absolute and '..' paths are rejected). VisualizationMode renders \
             this one capture in a Visualization mode and then restores the current one (colors: world_query \
             IncludeResources: render VisualizationMode description). To keep a mode on, tuning_patch render \
             {\"VisualizationMode\": ...}. The PNG metadata records the mode",
            capture,
        ),
        EditorCommand::control(
            "render_turnaround",
            "See an entity (with its children) or the open prefab from every side in one PNG: a 3x2 sheet framed to \
             fit it, quarter / front / right on top, back / left / top below, always from the same places so two \
             sheets compare before and after an edit. Moves no camera. Uses the scene's own light; other entities may \
             stand in the way (a prefab open by itself has none). A closer look from one side is render_capture with \
             View: this result's Position and LookAt",
            turnaround,
        ),
        EditorCommand::control(
            "render_record",
            "Record a few seconds of the viewport: one PNG sheet of stills spread over the time, which shows how \
             something moves at a glance, and an .mp4 beside it when Path ends in .mp4 (needs ffmpeg), with the game's \
             sound. The answer's sound part says in numbers what a listener would hear: loudness and peak in dB (0 is \
             full scale, -60 and below silence), left/right balance (-1 to 1), clipped samples (crackling), \
             low/middle/high shares and the levels every quarter second. The game runs on at its exact speed however \
             slowly the frames draw, and pauses again if it was paused. An effect open by itself starts from its first \
             frame, so two recordings compare",
            record,
        ),
        EditorCommand::control(
            "prefab_thumbnail",
            "Render a thumbnail PNG of a prefab: spawns it at its own position, frames it from the front as the active \
             camera sees, captures and removes it again. Meant for engine://editor/scenes/prefab_thumbnail.scene.json \
             (a camera and a light only). Path is a logical VFS path such as 'capture/thumbnails/<name>.png'",
            thumbnail,
        )
        .only_for_editor(),
    ]
}

fn no_renderer() -> Error {
    let message = "the engine draws nothing on this machine or was started without (start with --render or --window)";
    Error::new(ErrorCode::Unsupported, message)
}

#[derive(Clone, Debug, Reflect)]
struct View {
    /// World position to look from
    #[field(required)]
    position: WorldPosition,
    /// World position at the center of the image
    #[field(required)]
    look_at: WorldPosition,
}

impl View {
    fn pose(&self) -> Result<Transform> {
        const LEAST_DISTANCE_M: f64 = 1e-3;
        if self.look_at.offset_from(self.position).length() < LEAST_DISTANCE_M {
            bail!("View: 'Position' and 'LookAt' are the same point");
        }
        let mut pose = Transform {
            position: self.position,
            ..Transform::default()
        };
        pose.look_at(self.look_at, Vec3::UP);
        Ok(pose)
    }
}

fn mode_shown(world: &mut World) -> Option<&mut VisualizationMode> {
    let tuning = world.resource_mut::<RenderTuning>()?;
    Some(&mut tuning.visualization_mode)
}

/// Draws in another mode, or in the one shown now without any.
fn in_mode<T>(
    runtime: &mut Runtime,
    mode: Option<VisualizationMode>,
    draw: impl FnOnce(&mut Runtime) -> Result<T>,
) -> Result<T> {
    let Some(mode) = mode else {
        return draw(runtime);
    };
    let shown = mode_shown(&mut runtime.world).map(|shown| std::mem::replace(shown, mode));
    let drawn = draw(runtime);
    if let (Some(place), Some(shown)) = (mode_shown(&mut runtime.world), shown) {
        *place = shown;
    }
    drawn
}

#[derive(Clone, Debug, Reflect)]
struct Capture {
    /// PNG to write, e.g. 'capture/<name>.png'
    path: String,
    /// true puts the picture itself in the answer
    include_base64: bool,
    /// Left out: the mode shown now
    visualization_mode: Option<VisualizationMode>,
    /// Take this one capture from here without moving any camera (default: the active camera). Leaves out the game's UI
    /// and depth of field; the field of view stays the active camera's
    view: Option<View>,
}

fn capture(commands: &mut EditorCommands, params: Capture) -> Result<Json> {
    let runtime = commands.runtime_mut();
    if !runtime.has_graphics() {
        return Err(no_renderer());
    }
    let pose = params.view.as_ref().map(View::pose).transpose()?;
    let file = match params.path.as_str() {
        "" => None,
        path => Some(find_writable_capture_png(runtime, path)?),
    };
    let (picture, mut metadata) = in_mode(runtime, params.visualization_mode, |runtime| {
        let picture = if let Some(pose) = &pose {
            runtime.draw_settled_picture_from(pose)?
        } else {
            let picture = runtime.draw_settled_picture()?;
            runtime.draw_window_picture()?.unwrap_or(picture)
        };
        Ok((picture, runtime.capture_metadata()))
    })?;
    if let Some(view) = &params.view {
        metadata.set("View", Reflect::to_json(view, FieldFilter::All));
    }
    if let Some(file) = &file {
        save_png(file, &picture, Some(&metadata))?;
    }
    let mode = metadata
        .get("Tuning")
        .get("render")
        .get("VisualizationMode");
    let mut answer = json_object! {
        "Width": picture.width,
        "Height": picture.height,
        "Path": file.map(|file| path_text(&file)).unwrap_or_default(),
        "MeanLuminance": mean_luminance(&picture),
        "CenterPixelRgba": center_pixel(&picture),
        "VisualizationMode": mode.clone(),
    };
    if params.include_base64 {
        let png = encode_png(&picture, Some(&metadata))?;
        answer.set("PngBase64", STANDARD.encode(png));
    }
    Ok(answer)
}

fn mean_luminance(picture: &Picture) -> f64 {
    let pixels = picture.rgba8.as_chunks::<4>().0;
    let luminance = |&[red, green, blue, _]: &[u8; 4]| {
        let [red, green, blue] = [red, green, blue].map(f64::from);
        (0.2126 * red + 0.7152 * green + 0.0722 * blue) / 255.0
    };
    pixels.iter().map(luminance).sum::<f64>() / pixels.len().max(1) as f64
}

fn center_pixel(picture: &Picture) -> Vec<Json> {
    let center = picture.height / 2 * picture.width + picture.width / 2;
    let pixel = picture.rgba8.as_chunks::<4>().0[center as usize];
    pixel.map(Json::from).to_vec()
}

/// From the subject toward the camera, in the subject's own axes.
const SIDES: [(&str, Vec3); 6] = [
    ("quarter", Vec3::new(0.55, 0.45, -1.0)),
    ("front", Vec3::new(0.0, 0.1, -1.0)),
    ("right", Vec3::new(1.0, 0.1, 0.0)),
    ("back", Vec3::new(0.0, 0.1, 1.0)),
    ("left", Vec3::new(-1.0, 0.1, 0.0)),
    ("top", Vec3::new(0.0, 1.0, -0.01)),
];
const TURNAROUND_COLUMNS: u32 = 3;
const TURNAROUND_ROWS: u32 = SIDES.len() as u32 / TURNAROUND_COLUMNS;
const MAX_TURNAROUND_CELL_PIXELS: u32 = 512;

#[derive(Clone, Debug, Reflect)]
struct Turnaround {
    /// PNG to write, e.g. 'capture/<name>.png'
    #[field(required)]
    path: String,
    /// The entity to look at, with its children, by uuid or name; empty is the open prefab
    uuid: String,
    /// As in render_capture, e.g. WorldNormal or Roughness
    visualization_mode: Option<VisualizationMode>,
}

fn turnaround(commands: &mut EditorCommands, params: Turnaround) -> Result<Json> {
    let runtime = commands.runtime_mut();
    if !runtime.has_graphics() {
        return Err(no_renderer());
    }
    let subject = if params.uuid.is_empty() {
        let root = runtime.find_open_prefab_root();
        root.ok_or_else(|| {
            Error::invalid(
                "'Uuid' of the entity to look at is required while a scene, not a prefab, is loaded",
            )
        })?
    } else {
        find_target(&runtime.world, &params.uuid)?
    };
    let file = find_writable_capture_png(runtime, &params.path)?;
    let world = &runtime.world;
    let parts = world.with_descendants(&[subject]);
    let bounds = measure_entities(world, runtime.assets(), &parts)
        .ok_or_else(|| refused("the entity has no Transform, so there is nothing to look at"))?;
    let lens = active_lens(world);
    if lens.kind != ProjectionKind::Perspective {
        let message =
            "render_turnaround needs a perspective active camera; this scene's is orthographic";
        return Err(Error::new(ErrorCode::Unsupported, message));
    }
    let heading = heading_of(world, subject);
    let poses =
        SIDES.map(|(_, side)| frame_bounds(&bounds, (heading * side).as_dvec3(), lens.fov_y_deg));

    let (pictures, metadata) = in_mode(runtime, params.visualization_mode, |runtime| {
        let showed_cameras = show_cameras(runtime, false);
        let draw = |pose| runtime.draw_settled_picture_from(pose);
        let pictures: Result<Vec<_>> = poses.iter().map(draw).collect();
        show_cameras(runtime, showed_cameras);
        Ok((pictures?, runtime.capture_metadata()))
    })?;
    let (sheet, cell_pixels) = turnaround_sheet(&pictures);
    save_png(&file, &sheet, Some(&metadata))?;

    let views = SIDES.iter().zip(&poses).zip(0..);
    let views: Vec<_> = views
        .map(|(((name, _), pose), index)| {
            json_object! {
                "Name": *name,
                "Column": index % TURNAROUND_COLUMNS,
                "Row": index / TURNAROUND_COLUMNS,
                "Position": pose.position.to_json(FieldFilter::All),
            }
        })
        .collect();
    Ok(json_object! {
        "Path": path_text(&file),
        "Width": sheet.width,
        "Height": sheet.height,
        "CellPixels": cell_pixels,
        "Views": views,
        "LookAt": numbers(bounds.center()),
        "BoundsMin": numbers(bounds.min),
        "BoundsMax": numbers(bounds.max),
    })
}

fn numbers(vector: DVec3) -> Vec<Json> {
    vec![vector.x.into(), vector.y.into(), vector.z.into()]
}

fn active_lens(world: &World) -> Projection {
    let camera = choose_active_camera(world).entity;
    let lens = camera.and_then(|camera| world.get::<Projection>(camera));
    lens.cloned().unwrap_or_default()
}

/// How far an entity is turned to the side.
fn heading_of(world: &World, entity: EntityId) -> Quat {
    let place = world.get::<GlobalTransform>(entity);
    let forward = place.map_or(Vec3::FORWARD, |place| place.rotation * Vec3::FORWARD);
    Quat::from_axis_angle(Vec3::UP, (-forward.x).atan2(-forward.z))
}

/// The middle square of each picture, and how many pixels wide it is there.
fn turnaround_sheet(pictures: &[Picture]) -> (Picture, u32) {
    let first = &pictures[0];
    let cell_pixels = first
        .width
        .min(first.height)
        .min(MAX_TURNAROUND_CELL_PIXELS);
    let (width, height) = (
        cell_pixels * TURNAROUND_COLUMNS,
        cell_pixels * TURNAROUND_ROWS,
    );
    let mut sheet = filled_picture(width, height, 0);
    for (index, picture) in (0..).zip(pictures) {
        let square = picture.width.min(picture.height);
        let from = PixelRect {
            x: (picture.width - square) / 2,
            y: (picture.height - square) / 2,
            width: square,
            height: square,
        };
        let to = PixelRect {
            x: index % TURNAROUND_COLUMNS * cell_pixels,
            y: index / TURNAROUND_COLUMNS * cell_pixels,
            width: cell_pixels,
            height: cell_pixels,
        };
        draw_part(picture, from, &mut sheet, to);
    }
    (sheet, cell_pixels)
}

#[derive(Clone, Debug, Reflect)]
struct Record {
    /// 'capture/<name>.png' for the sheet of stills alone, 'capture/<name>.mp4' for a video too (its sheet is
    /// <name>.png beside it)
    #[field(required)]
    path: String,
    #[field(range(0.01, 30.0), default = 3.0)]
    duration_sec: f64,
    #[field(range(10.0, 60.0), default = 30)]
    frames_per_sec: u32,
    /// Images on the sheet, spread evenly over the time, left to right and then down
    #[field(range(1.0, 16.0), default = 8)]
    still_count: u32,
    /// Look from here for the whole recording (default: what the viewport shows)
    view: Option<View>,
}

fn record(commands: &mut EditorCommands, params: Record) -> Result<Json> {
    const BETWEEN_LOOKS: Duration = Duration::from_millis(20);
    let frames = (params.duration_sec * f64::from(params.frames_per_sec)).round() as u32;
    let options = RecordingOptions {
        frames_per_sec: params.frames_per_sec,
        frame_count: frames.max(params.still_count),
        still_count: params.still_count,
        view: params.view.as_ref().map(View::pose).transpose()?,
        ..RecordingOptions::default()
    };
    if !commands.runtime().has_graphics() {
        return Err(no_renderer());
    }
    commands.start_recording(&params.path, options)?;
    while commands.is_filming() {
        match commands.step_frame() {
            Ok(FrameEnd::Continue) if commands.runtime().is_minimized() => {
                commands.cancel_recording();
                let message = "the window was minimized, so there is nothing to record";
                return Err(Error::new(ErrorCode::Cancelled, message));
            }
            Ok(FrameEnd::Continue) => {}
            Ok(FrameEnd::Quit) => commands.cancel_recording(),
            Err(error) => {
                commands.cancel_recording();
                return Err(error).context("recording");
            }
        }
    }
    loop {
        if let Some(ended) = commands.take_ended_recording() {
            return ended;
        }
        std::thread::sleep(BETWEEN_LOOKS);
    }
}

#[derive(Clone, Debug, Reflect)]
struct Thumbnail {
    /// The prefab file
    #[field(required)]
    prefab: String,
    /// Such as 'capture/thumbnails/<name>.png'
    #[field(required)]
    path: String,
}

fn thumbnail(commands: &mut EditorCommands, params: Thumbnail) -> Result<Json> {
    const FROM: DVec3 = DVec3::new(0.55, 0.45, -1.0);
    let runtime = commands.runtime_mut();
    if !runtime.has_graphics() {
        return Err(no_renderer());
    }
    let file = find_writable_capture_png(runtime, &params.path)?;
    if choose_active_camera(&runtime.world).entity.is_none() {
        return Err(refused(
            "the scene has no camera to frame the prefab; load \
             engine://editor/scenes/prefab_thumbnail.scene.json",
        ));
    }
    let fov_y: Degrees = active_lens(&runtime.world).fov_y_deg;
    let root = Uuid::new_random();
    runtime.world.spawn_prefab_now(PendingSpawn {
        prefab: PrefabPath::from_text(&params.prefab),
        root,
        options: SpawnOptions::default(),
    })?;
    runtime.world.sync_transforms();
    let entity = runtime.world.entities().find_by_uuid(root);
    let entity = entity.expect("the prefab was just spawned");
    let parts = runtime.world.with_descendants(&[entity]);
    let bounds = measure_entities(&runtime.world, runtime.assets(), &parts);
    let bounds = bounds.unwrap_or_default();
    let picture = runtime.draw_settled_picture_from(&frame_bounds(&bounds, FROM, fov_y));
    runtime.world.despawn(entity);
    runtime.world.sync_transforms();

    let picture = picture?;
    save_png(&file, &picture, None)?;
    Ok(json_object! {
        "Prefab": params.prefab,
        "Path": path_text(&file),
        "Width": picture.width,
        "Height": picture.height,
        "BoundsMin": numbers(bounds.min),
        "BoundsMax": numbers(bounds.max),
    })
}
