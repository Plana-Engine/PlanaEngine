//! Pictures and films of the running game, on a machine with a graphics card or a driver that draws in software.

use std::path::PathBuf;
use std::sync::Arc;

use plana_agent::recorder::RecordingOptions;
use plana_agent::screenshot::save_screenshot;
use plana_asset::format::{MeshHeader, StaticVertex, SubmeshRecord};
use plana_asset::mesh::Mesh;
use plana_audio::{Sound, SoundCategory, encode_wav_pcm16};
use plana_core::AUDIO_SAMPLE_RATE_HZ;
use plana_core::error::ErrorCode;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::uuid::Uuid;
use plana_pictures::file::{read_png, read_png_metadata};
use plana_platform::process::find_executable_on_path;
use plana_render::Picture;
use plana_runtime::sounds::Audio;
use plana_world::components::Transform;
use plana_world::debug_draw::DebugDrawParams;
use plana_world::entity::EntityId;
use plana_world::world_systems::choose_active_camera;

use crate::engine::TestEngine;

const SCENE: &str = "game://scenes/stage.scene.json";
const CRATE: &str = "game://prefabs/crate.prefab.json";
const THUMBNAIL_SCENE: &str = "engine://editor/scenes/prefab_thumbnail.scene.json";
const SPARKS: &str = "game://particles/sparks.particle.json";

const SHEET: &str = "game://made/sheet";

/// One triangle.
fn sheet() -> Mesh {
    let bounding_sphere = [0.0, 0.0, 0.0, 1.0];
    let corners = [[0.0, 1.0, 0.0], [-1.0, 0.0, 0.0], [1.0, 0.0, 0.0]];
    let mut submesh = SubmeshRecord {
        vertex_count: 3,
        bounding_sphere,
        ..SubmeshRecord::default()
    };
    submesh.lods[0].index_count = 3;
    Mesh {
        header: MeshHeader {
            total_vertex_count: 3,
            total_index_count: 3,
            submesh_count: 1,
            bounding_sphere,
            ..MeshHeader::default()
        },
        submeshes: vec![submesh],
        material_paths: vec![String::new()],
        vertices: corners
            .map(|position| StaticVertex {
                position,
                ..StaticVertex::default()
            })
            .into(),
        indices: vec![0, 1, 2],
        ..Mesh::default()
    }
}

fn crate_with(mesh: &str) -> String {
    format!(
        r#"{{"schema_version": 5, "entities": [
            {{"uuid": "018f3a10-0000-4000-8000-0000000000a1", "name": "Crate", "components": {{
                "Transform": {{}}{mesh}}}}},
            {{"uuid": "018f3a10-0000-4000-8000-0000000000a2", "name": "Lid", "components": {{
                "Transform": {{"position": [0, 1, 0]}}{mesh},
                "ChildOf": {{"parent": "018f3a10-0000-4000-8000-0000000000a1"}}}}}}]}}"#
    )
}

fn files() -> Vec<(&'static str, String)> {
    let mesh = |path: &str| format!(r#", "Mesh": {{"mesh_asset_path": "{path}"}}"#);
    let stage = r#"{"schema_version": 5, "scene_name": "stage", "entities": [
        {"name": "Eye", "components": {
            "Transform": {"position": [0, 1, 5]}, "Camera": {"is_active": true}, "Projection": {"fov_y_deg": 50}}},
        {"name": "Sun", "components": {
            "Transform": {"rotation": [-45, 30, 0]}, "DirectionalLight": {}}},
        {"name": "Ball", "components": {
            "Transform": {"position": [0.4, 1, 0]}, "Mesh": {"mesh_asset_path": "engine://primitives/sphere"}}}]}"#;
    let sparks = r#"{"schema_version": 1, "emitters": [{
        "name": "sparks", "max_particles": 64, "spawn": {"rate_per_sec": 60},
        "init": [{"type": "Lifetime", "sec": 0.5}, {"type": "Size", "m": 0.2}],
        "render": {"type": "Sprite", "blend_mode": "Additive", "emissive_nits": 500}}]}"#;
    let glow = sparks.replace(r#""m": 0.2"#, r#""m": 1"#);
    let glow = glow.replace("500}", "20000}");
    let with_glow = stage.replace(
        r#"{"name": "Ball","#,
        r#"{"name": "Glow", "components": {
            "Transform": {"position": [-0.8, 1, 0]},
            "ParticleEffect": {"effect_path": "game://particles/glow.particle.json"}}},
        {"name": "Ball","#,
    );
    vec![
        ("scenes/stage.scene.json", stage.to_owned()),
        (
            "scenes/sheet.scene.json",
            stage.replace("engine://primitives/sphere", SHEET),
        ),
        (
            "prefabs/crate.prefab.json",
            crate_with(&mesh("engine://primitives/box")),
        ),
        ("prefabs/bare.prefab.json", crate_with("")),
        (
            "prefabs/unreadable.prefab.json",
            crate_with(&mesh("engine://models/no_such_mesh")),
        ),
        ("particles/sparks.particle.json", sparks.to_owned()),
        ("particles/glow.particle.json", glow),
        ("scenes/glow.scene.json", with_glow),
    ]
}

struct Studio(TestEngine);

impl Studio {
    fn open(scene: &str, size: (u32, u32)) -> Option<Self> {
        TestEngine::drawing(&files(), scene, size).map(Self)
    }
    fn frames(&mut self, count: u32) {
        for _ in 0..count {
            self.0.commands.step_frame().unwrap();
        }
    }
    #[track_caller]
    fn run(&mut self, command: &str, params: Json) -> Json {
        self.0.call(command, params).unwrap()
    }
    #[track_caller]
    fn refusal(&mut self, command: &str, params: Json) -> String {
        self.0.call(command, params).unwrap_err().message
    }
    fn file(&self, name: &str) -> PathBuf {
        self.0.folder.path().join("capture").join(name)
    }
    fn picture(&self, name: &str) -> Picture {
        read_png(&self.file(name)).unwrap()
    }
    fn camera(&self) -> Transform {
        let world = &self.0.commands.runtime().world;
        let camera = choose_active_camera(world).entity.unwrap();
        world.expect::<Transform>(camera).clone()
    }
    fn entities(&self) -> usize {
        self.0
            .commands
            .runtime()
            .world
            .query::<EntityId>()
            .into_iter()
            .count()
    }
}

#[track_caller]
fn assert_near(value: &Json, expected: f64, tolerance: f64) {
    let value = value.as_f64().expect("a number");
    assert!((value - expected).abs() <= tolerance, "{value}");
}

/// Up to the noise of what builds up over frames.
fn looks_like(left: &Picture, right: &Picture) -> bool {
    assert_eq!((left.width, left.height), (right.width, right.height));
    let pairs = left.rgba8.iter().zip(&right.rgba8);
    let changed = pairs.filter(|(left, right)| left.abs_diff(**right) > 8);
    changed.count() * 200 < left.rgba8.len()
}

#[test]
fn an_engine_without_a_renderer_refuses_pictures() {
    let mut engine = TestEngine::new();
    let path = "capture/x.png";
    let calls = [
        ("render_capture", json_object! {}),
        ("render_turnaround", json_object! { "path": path }),
        ("render_record", json_object! { "path": path }),
        ("perf_costs", json_object! {}),
        (
            "prefab_thumbnail",
            json_object! { "prefab": CRATE, "path": path },
        ),
    ];
    for (command, params) in calls {
        let error = engine.call(command, params).unwrap_err();
        assert_eq!(error.code, ErrorCode::Unsupported, "{command}");
        assert!(error.message.contains("--render"), "{error}");
    }
}

#[test]
fn what_things_cost_is_measured_while_the_game_stands_still() {
    let Some(mut studio) = Studio::open("game://scenes/glow.scene.json", (192, 128)) else {
        return;
    };
    studio.frames(30);
    let before = (studio.entities(), studio.0.commands.runtime().tick());
    let costs = studio.run("perf_costs", json_object! { "most": 2, "max_sec": 1 });
    let after = (studio.entities(), studio.0.commands.runtime().tick());
    assert_eq!(after, before);

    assert!(costs["frame"]["gpu_ms"].as_f64() > Some(0.0));
    let kinds = costs["kinds"].elements().iter();
    let kinds: Vec<_> = kinds
        .map(|kind| (kind.str_or("kind", ""), kind["things"].as_u64()))
        .collect();
    assert_eq!(kinds, [("Effect", Some(1)), ("Mesh", Some(1))]);
    for thing in costs["things"].elements() {
        let costs = [&thing["gpu_ms"], &thing["cpu_ms"]];
        assert!(costs.iter().any(|ms| ms.as_f64() > Some(0.0)));
        let entity = &thing["entities"].elements()[0];
        match thing.str_or("kind", "") {
            "Effect" => assert_eq!(entity.str_or("name", ""), "Glow"),
            _ => assert_eq!(thing.str_or("name", ""), "engine://primitives/sphere"),
        }
    }
}

#[test]
fn the_renderer_tells_what_it_draws_and_on_what() {
    let mut without = TestEngine::new();
    for part in ["render", "rhi"] {
        let state = without.call("engine_state", json_object! { "part": part });
        assert_eq!(state.unwrap(), Json::Null, "{part}");
    }
    let Some(mut studio) = Studio::open(SCENE, (192, 128)) else {
        return;
    };
    studio.frames(3);
    let render = studio.run("engine_state", json_object! { "part": "render" });
    assert_eq!(render["width"].as_u64(), Some(192));
    assert_eq!(render["pictures"].as_u64(), Some(3));
    assert_eq!(render["instances"].as_u64(), Some(1), "the ball");
    assert!(render["triangles"].as_u64() > Some(100));
    assert_eq!(render["local_lights"].as_u64(), Some(0));
    let card = studio.run("engine_state", json_object! { "part": "rhi" });
    assert_ne!(card.str_or("name", ""), "");
    let performance = studio.run("perf_inspect", Json::object());
    let memory = &performance["memory"];
    let used = memory["gpu_used_mb"].as_f64().unwrap();
    assert!(used > 1.0, "{used}");
    assert!(memory["gpu_reserved_mb"].as_f64() >= Some(used));
    let parts = memory["gpu_parts"].elements().iter();
    let sum: f64 = parts.map(|part| part["mb"].as_f64().unwrap()).sum();
    assert!((sum - used).abs() < 2.0, "{sum} of {used}");
    let buffers = memory["mesh_buffers"].elements();
    assert_eq!(buffers[0].str_or("name", ""), "vertices");
    for buffer in buffers {
        let mb = |name: &str| buffer[name].as_f64().unwrap();
        let taken = mb("used_mb") + mb("gaps_mb");
        assert!(taken <= mb("size_mb") && mb("size_mb") <= mb("limit_mb"));
    }

    let _sheet = studio
        .0
        .commands
        .runtime()
        .assets()
        .add_made(SHEET, sheet());
    let runtime = studio.0.commands.runtime_mut();
    runtime
        .load_scene("game://scenes/sheet.scene.json")
        .unwrap();
    studio.frames(3);
    let memory = &studio.run("perf_inspect", Json::object())["memory"];
    let [largest] = memory["largest_meshes"].elements() else {
        panic!("{memory:?}");
    };
    assert_eq!(largest.str_or("path", ""), SHEET);
    assert_eq!(largest["vertices"].as_u64(), Some(3));
    assert_eq!(largest["triangles"].as_u64(), Some(1));
    assert!(largest["mb"].as_f64() > Some(0.0));
}

#[test]
fn a_long_step_draws_its_last_frames_with_all_that_happened() {
    let play = |scene: &str, frames_of_steps: &[u32]| {
        let mut studio = Studio::open(scene, (192, 128))?;
        for &frames in frames_of_steps {
            studio.run("sim_step", json_object! { "frames": frames });
        }
        studio.run(
            "render_capture",
            json_object! { "path": "capture/after.png" },
        );
        let render = studio.run("engine_state", json_object! { "part": "render" });
        let pictures = render["pictures"].as_u64().unwrap();
        Some((studio.picture("after.png"), pictures))
    };
    let glow = "game://scenes/glow.scene.json";
    let Some((each_drawn, pictures_of_each)) = play(glow, &[1; 61]) else {
        return;
    };
    let (last_drawn, pictures_of_last) = play(glow, &[1, 60]).unwrap();
    assert_eq!(pictures_of_each - pictures_of_last, 52);
    assert!(looks_like(&each_drawn, &last_drawn));
    let (without_glow, _) = play(SCENE, &[1, 60]).unwrap();
    assert!(!looks_like(&without_glow, &last_drawn));
}

#[test]
fn a_capture_from_another_place_leaves_the_camera_and_the_mode_alone() {
    let Some(mut studio) = Studio::open(SCENE, (192, 128)) else {
        return;
    };
    studio.frames(3);
    let view = |x: f64, y: f64, z: f64, to_x: f64| {
        json_object! {
            "position": vec![Json::from(x), y.into(), z.into()],
            "look_at": vec![Json::from(to_x), 1.0.into(), 0.0.into()],
        }
    };
    let capture = |studio: &mut Studio, name: &str, view: Option<Json>| {
        let mut params = json_object! { "path": format!("capture/{name}.png") };
        if let Some(view) = view {
            params.set("view", view);
        }
        studio.run("render_capture", params);
        studio.picture(&format!("{name}.png"))
    };
    let camera = studio.camera();
    let from_camera = capture(&mut studio, "camera", None);
    let from_same_place = capture(&mut studio, "same", Some(view(0.0, 1.0, 5.0, 0.0)));
    let side = view(6.0, 2.0, 0.0, 0.0);
    let from_side = capture(&mut studio, "side", Some(side.clone()));
    let again = capture(&mut studio, "again", None);
    assert!(looks_like(&from_same_place, &from_camera));
    assert!(!looks_like(&from_side, &from_camera));
    assert!(looks_like(&again, &from_camera));
    assert_eq!(studio.camera(), camera);

    let metadata = read_png_metadata(&studio.file("side.png")).unwrap();
    let metadata = Json::parse(metadata.unwrap().as_bytes()).unwrap();
    assert_eq!(metadata["view"].to_compact_text(), side.to_compact_text());
    assert_near(&metadata["drawn_camera"]["position"][0], 6.0, 1e-9);
    let params = json_object! { "path": "capture/side.png", "load_scene": false };
    let restored = studio.run("capture_restore", params);
    let mut warnings = restored["warnings"].elements().iter();
    assert!(warnings.any(|warning| warning.as_str().unwrap().contains("look_at")));

    let compare = json_object! {
        "before": "capture/camera.png", "after": "capture/again.png", "path": "capture/sheet.png",
    };
    let compared = studio.run("capture_compare", compare);
    let warning = compared.str_or("warning", "");
    assert!(warning.starts_with("no visible change"), "{warning}");

    let params = json_object! { "visualization_mode": "BaseColor", "include_base64": true };
    let shown = studio.run("render_capture", params);
    assert_eq!(shown["visualization_mode"].as_str(), Some("BaseColor"));
    assert_eq!(shown.get("path"), Some(&Json::Null));
    assert!(shown.str_or("png_base64", "").starts_with("iVBORw0KGgo"));
    assert_eq!(shown["center_pixel_rgba"].elements().len(), 4);
    let shown = studio.run("render_capture", Json::object());
    assert_eq!(shown["visualization_mode"].as_str(), Some("Lit"));
    let luminance = shown["mean_luminance"].as_f64().unwrap();
    assert!(luminance > 0.0 && luminance < 1.0, "{luminance}");

    let nowhere = json_object! { "view": view(1.0, 1.0, 0.0, 1.0) };
    let refused = studio.refusal("render_capture", nowhere);
    assert!(refused.contains("same point"), "{refused}");
    let position = json_object! { "position": vec![Json::from(1), 1.into(), 1.into()] };
    let refused = studio.refusal("render_capture", json_object! { "view": position });
    assert!(refused.contains("look_at"), "{refused}");
    let unknown = json_object! { "visualization_mode": "Pretty" };
    let refused = studio.refusal("render_capture", unknown);
    assert!(refused.contains("WorldNormal"), "{refused}");
    let capture = json_object! { "path": "capture/frame.rdc" };
    let refused = studio.refusal("renderdoc_capture", capture);
    assert!(refused.contains("RenderDoc is not attached"), "{refused}");
}

fn shows_cameras(studio: &mut Studio) -> &mut bool {
    let world = &mut studio.0.commands.runtime_mut().world;
    &mut world.resource_mut::<DebugDrawParams>().unwrap().cameras
}

#[test]
fn a_turnaround_shows_the_open_prefab_from_six_sides() {
    let Some(mut studio) = Studio::open(CRATE, (192, 128)) else {
        return;
    };
    let camera = studio.camera();
    *shows_cameras(&mut studio) = true;
    let params = |uuid: &str| json_object! { "path": "capture/crate.png", "uuid": uuid };
    let sheet = studio.run("render_turnaround", params(""));
    let views = sheet["views"].elements();
    assert_eq!(views.len(), 6);
    assert_eq!(views[1]["name"].as_str(), Some("front"));
    assert!(views[1]["position"][2].as_f64().unwrap() < -1.0);
    assert_near(&sheet["bounds_max"][1], 1.5, 1e-6);
    let picture = studio.picture("crate.png");
    assert_eq!((picture.width, picture.height), (384, 256));
    assert_eq!(studio.camera(), camera);
    assert!(*shows_cameras(&mut studio));

    let outside = json_object! { "path": "../crate.png" };
    studio.refusal("render_turnaround", outside);
    let stranger = Uuid::new_random().to_string();
    let refused = studio.refusal("render_turnaround", params(&stranger));
    assert!(refused.contains("no alive entity"), "{refused}");
    studio.run("scene_load", json_object! { "path": SCENE });
    let refused = studio.refusal("render_turnaround", params(""));
    assert!(refused.contains("'uuid'"), "{refused}");
}

#[test]
fn a_thumbnail_frames_a_prefab_and_leaves_the_world_as_it_was() {
    let Some(mut studio) = Studio::open(THUMBNAIL_SCENE, (128, 128)) else {
        return;
    };
    let (camera, entities) = (studio.camera(), studio.entities());
    let params = |prefab: &str| {
        json_object! {
            "prefab": format!("game://prefabs/{prefab}.prefab.json"),
            "path": format!("capture/thumbnails/{prefab}.png"),
        }
    };
    let framed = studio.run("prefab_thumbnail", params("crate"));
    assert_near(&framed["bounds_min"][1], -0.5, 1e-6);
    assert_near(&framed["bounds_max"][1], 1.5, 1e-6);
    let picture = studio.picture("thumbnails/crate.png");
    assert_eq!((picture.width, picture.height), (128, 128));
    let pixels = picture.rgba8.as_chunks::<4>().0;
    assert_ne!(pixels[64 * 128 + 64], pixels[128 + 1]);

    // A box of 1 m stands for what has no mesh, or none that can be read.
    let bare = studio.run("prefab_thumbnail", params("bare"));
    assert_near(&bare["bounds_max"][1], 0.5, 1e-6);
    let unreadable = studio.run("prefab_thumbnail", params("unreadable"));
    assert_near(&unreadable["bounds_min"][1], -0.5, 1e-6);

    std::fs::create_dir_all(studio.file("taken.png")).unwrap();
    let to = |path: &str| json_object! { "prefab": CRATE, "path": path };
    for refused in [
        json_object! { "prefab": CRATE },
        to("../crate.png"),
        to("capture/taken.png"),
        to("game://crate.png"),
        to("capture/crate.json"),
        params("none"),
    ] {
        studio.refusal("prefab_thumbnail", refused);
    }
    assert_eq!(studio.entities(), entities);
    assert_eq!(studio.camera(), camera);

    let world = &mut studio.0.commands.runtime_mut().world;
    let only_camera = choose_active_camera(world).entity.unwrap();
    world.despawn(only_camera);
    let refused = studio.refusal("prefab_thumbnail", params("crate"));
    assert!(refused.contains("camera"), "{refused}");
}

fn recording(frame_count: u32, still_count: u32) -> RecordingOptions {
    RecordingOptions {
        frame_count,
        still_count,
        ..RecordingOptions::default()
    }
}

#[test]
fn a_recording_shows_an_effect_over_time_on_one_sheet() {
    let Some(mut studio) = Studio::open(SPARKS, (320, 180)) else {
        return;
    };
    studio.0.commands.runtime_mut().set_paused(true);
    let params = json_object! {
        "path": "capture/sparks.png", "duration_sec": 1.0, "frames_per_sec": 20, "still_count": 4,
    };
    let recorded = studio.run("render_record", params);
    assert_eq!(recorded["frames"].as_u32(), Some(20));
    assert!(recorded["video_path"].is_null());
    let stills = recorded["stills"].elements();
    assert_eq!(stills.len(), 4);
    assert_near(&stills[3]["at_sec"], 0.95, 1e-9);
    assert_near(&recorded["sound"]["silent_sec"], 1.0, 1e-9);
    assert!(studio.0.commands.runtime().is_paused());
    let sheet = studio.picture("sparks.png");
    assert_eq!((sheet.width, sheet.height), (640, 360));

    // One that the Editor starts takes the frames that the engine draws anyway.
    let commands = &mut studio.0.commands;
    commands
        .start_recording("capture/queued.png", recording(6, 2))
        .unwrap();
    let other = json_object! { "path": "capture/other.png" };
    let refused = studio.refusal("render_record", other);
    assert!(refused.contains("still running"), "{refused}");
    assert!(!studio.file("queued.png").exists());
    studio.frames(6);
    assert!(studio.file("queued.png").exists());

    let commands = &mut studio.0.commands;
    assert!(commands.take_ended_recording().unwrap().is_ok());
    assert!(commands.take_ended_recording().is_none());
    let options = RecordingOptions {
        plays_simulation: false,
        ..recording(160, 16)
    };
    commands
        .start_recording("capture/open_end.png", options)
        .unwrap();
    assert!(commands.runtime().is_paused());
    studio.frames(12);
    let commands = &mut studio.0.commands;
    commands.finish_recording();
    assert!(commands.take_ended_recording().is_none());
    studio.frames(1);
    let ended = studio.0.commands.take_ended_recording().unwrap().unwrap();
    assert_eq!(ended["frames"].as_u32(), Some(13));
    assert_eq!(ended["stills"].elements().len(), 2);
    assert_eq!(studio.picture("open_end.png").height, 180);

    let commands = &mut studio.0.commands;
    commands
        .start_recording("capture/cancelled.png", recording(9, 1))
        .unwrap();
    studio.frames(2);
    let commands = &mut studio.0.commands;
    commands.cancel_recording();
    let ended = commands.take_ended_recording().unwrap();
    assert_eq!(ended.unwrap_err().code, ErrorCode::Cancelled);
    assert!(!commands.is_recording() && commands.runtime().is_paused());
    assert!(!studio.file("cancelled.png").exists());
}

/// Half a second of a loud tone on the left only.
fn play_tone(studio: &mut Studio) {
    let file = studio.0.folder.path().join("tone.wav");
    let samples = (0..AUDIO_SAMPLE_RATE_HZ / 2).map(|frame| {
        let phase = frame as f32 / AUDIO_SAMPLE_RATE_HZ as f32 * 1000.0;
        [0.5 * (phase * std::f32::consts::TAU).sin(), 0.0]
    });
    std::fs::write(
        &file,
        encode_wav_pcm16(&samples.collect::<Vec<_>>()).unwrap(),
    )
    .unwrap();
    let sound = Arc::new(Sound::parse(std::fs::read(file).unwrap()).unwrap());
    let world = &mut studio.0.commands.runtime_mut().world;
    let audio = &mut world.service_mut::<Audio>().unwrap().engine;
    let stream = audio.open_stream(&sound, SoundCategory::Effects, "tone");
    audio.play(stream.unwrap(), 0);
}

#[test]
fn a_video_has_the_pictures_the_sound_and_the_moments() {
    // An odd size, which the video cannot have.
    let Some(mut studio) = Studio::open(SCENE, (161, 91)) else {
        return;
    };
    studio.frames(1);
    play_tone(&mut studio);
    let has_ffmpeg = find_executable_on_path("ffmpeg").is_some();
    let video = json_object! { "path": "capture/tone.mp4", "duration_sec": 1.0, "still_count": 2 };
    if !has_ffmpeg {
        let refused = studio.refusal("render_record", video.clone());
        assert!(refused.contains("ffmpeg"), "{refused}");
    }
    let sheet = json_object! { "path": "capture/tone.png", "duration_sec": 1.0, "still_count": 2 };
    let heard = studio.run("render_record", if has_ffmpeg { video } else { sheet });
    let sound = &heard["sound"];
    assert_near(&sound["peak_db"], -6.0, 0.5);
    assert_near(&sound["balance"], -1.0, 0.02);
    assert_near(&sound["silent_sec"], 0.5, 0.26);
    assert!(sound["middle_share"].as_f64().unwrap() > 0.5);
    assert_eq!(sound["levels"].elements().len(), 4);
    if !has_ffmpeg {
        return;
    }

    let bytes = std::fs::read(studio.file("tone.mp4")).unwrap();
    let has = |name: &[u8]| bytes.windows(name.len()).any(|part| part == name);
    assert!(has(b"mp4a") && has(b"avc1"));
    let mut left = std::fs::read_dir(studio.file("")).unwrap().count();
    assert_eq!(left, 2, "the video and its sheet");
    let moment = json_object! { "path": "capture/tone.mp4", "at_sec": 0.2 };
    let read = studio.run("capture_read", moment);
    assert_near(&read["metadata"]["at_sec"], 0.2, 1e-9);
    assert!(read["metadata"]["drawn_camera"].is_object());

    // A folder where the video should go.
    std::fs::create_dir_all(studio.file("taken.mp4/inside")).unwrap();
    let taken = json_object! { "path": "capture/taken.mp4", "duration_sec": 0.1, "still_count": 1 };
    let refused = studio.refusal("render_record", taken);
    assert!(refused.contains("ffmpeg could not write"), "{refused}");
    left = std::fs::read_dir(studio.file("")).unwrap().count();
    assert_eq!(left, 4, "the sheet and the folder more");
}

#[test]
fn a_recording_leaves_the_play_as_the_person_set_it_meanwhile() {
    let Some(mut studio) = Studio::open(SCENE, (64, 64)) else {
        return;
    };
    let runtime = studio.0.commands.runtime_mut();
    runtime.set_paused(true);
    let commands = &mut studio.0.commands;
    commands
        .start_recording("capture/play.png", recording(8, 2))
        .unwrap();
    studio.frames(3);
    assert!(studio.0.commands.runtime().has_play_started());
    studio.frames(8);
    assert!(studio.0.commands.runtime().is_paused());

    let commands = &mut studio.0.commands;
    commands
        .start_recording("capture/stopped.png", recording(8, 2))
        .unwrap();
    studio.frames(3);
    let runtime = studio.0.commands.runtime_mut();
    runtime.stop_play().unwrap();
    studio.frames(8);
    let runtime = studio.0.commands.runtime();
    assert!(!runtime.has_play_started() && runtime.is_paused());
    assert!(studio.file("stopped.png").exists());
}

#[test]
fn screenshots_of_one_second_do_not_replace_each_other() {
    let Some(mut studio) = Studio::open(SCENE, (64, 64)) else {
        return;
    };
    studio.frames(1);
    let runtime = studio.0.commands.runtime_mut();
    let first = save_screenshot(runtime).unwrap();
    let second = save_screenshot(runtime).unwrap();
    assert_ne!(first.path, second.path);
    assert!(first.path.starts_with("capture/screenshot_"));
    // There is no clipboard without a window, and the file is saved all the same.
    assert!(first.copied_to_clipboard.is_err());
    assert_eq!(read_png(&second.file).unwrap().width, 64);
    assert!(read_png_metadata(&first.file).unwrap().is_some());
}
