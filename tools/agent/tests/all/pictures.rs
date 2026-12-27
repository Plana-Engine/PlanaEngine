//! Pictures and films of the running game, on a machine with a graphics card or a driver that draws in software.

use std::path::PathBuf;
use std::sync::Arc;

use plana_agent::picture_file::{read_png, read_png_metadata};
use plana_agent::recorder::RecordingOptions;
use plana_agent::screenshot::save_screenshot;
use plana_audio::{Sound, SoundCategory, write_wav_pcm16};
use plana_core::AUDIO_SAMPLE_RATE_HZ;
use plana_core::error::ErrorCode;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::uuid::Uuid;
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

fn crate_with(mesh: &str) -> String {
    format!(
        r#"{{"SchemaVersion": 5, "Entities": [
            {{"Uuid": "018f3a10-0000-4000-8000-0000000000a1", "Name": "Crate", "Components": {{
                "Transform": {{}}{mesh}}}}},
            {{"Uuid": "018f3a10-0000-4000-8000-0000000000a2", "Name": "Lid", "Components": {{
                "Transform": {{"Position": [0, 1, 0]}}{mesh},
                "ChildOf": {{"Parent": "018f3a10-0000-4000-8000-0000000000a1"}}}}}}]}}"#
    )
}

fn files() -> Vec<(&'static str, String)> {
    let mesh = |path: &str| format!(r#", "Mesh": {{"MeshAssetPath": "{path}"}}"#);
    let stage = r#"{"SchemaVersion": 5, "SceneName": "stage", "Entities": [
        {"Name": "Eye", "Components": {
            "Transform": {"Position": [0, 1, 5]}, "Camera": {"IsActive": true}, "Projection": {"FovYDeg": 50}}},
        {"Name": "Sun", "Components": {
            "Transform": {"Rotation": [-45, 30, 0]}, "DirectionalLight": {}}},
        {"Name": "Ball", "Components": {
            "Transform": {"Position": [0.4, 1, 0]}, "Mesh": {"MeshAssetPath": "engine://primitives/sphere"}}}]}"#;
    let sparks = r#"{"SchemaVersion": 1, "Emitters": [{
        "Name": "sparks", "MaxParticles": 64, "Spawn": {"RatePerSec": 60},
        "Init": [{"Type": "Lifetime", "Sec": 0.5}, {"Type": "Size", "M": 0.2}],
        "Render": {"Type": "Sprite", "BlendMode": "Additive", "EmissiveNits": 500}}]}"#;
    vec![
        ("scenes/stage.scene.json", stage.to_owned()),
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
        ("render_turnaround", json_object! { "Path": path }),
        ("render_record", json_object! { "Path": path }),
        (
            "prefab_thumbnail",
            json_object! { "Prefab": CRATE, "Path": path },
        ),
    ];
    for (command, params) in calls {
        let error = engine.call(command, params).unwrap_err();
        assert_eq!(error.code, ErrorCode::Unsupported, "{command}");
        assert!(error.message.contains("--render"), "{error}");
    }
}

#[test]
fn the_renderer_tells_what_it_draws_and_on_what() {
    let mut without = TestEngine::new();
    for part in ["render", "rhi"] {
        let state = without.call("engine_state", json_object! { "Part": part });
        assert_eq!(state.unwrap(), Json::Null, "{part}");
    }
    let Some(mut studio) = Studio::open(SCENE, (192, 128)) else {
        return;
    };
    studio.frames(3);
    let render = studio.run("engine_state", json_object! { "Part": "render" });
    assert_eq!(render.get("Width").as_u64(), Some(192));
    assert_eq!(render.get("Pictures").as_u64(), Some(3));
    assert_eq!(render.get("Instances").as_u64(), Some(1), "the ball");
    assert!(render.get("Triangles").as_u64() > Some(100));
    assert_eq!(render.get("LocalLights").as_u64(), Some(0));
    let card = studio.run("engine_state", json_object! { "Part": "rhi" });
    assert_ne!(card.str_or("Name", ""), "");
    let performance = studio.run("perf_inspect", Json::object());
    let used = performance.get("Memory").get("GpuUsedMb").as_f64();
    assert!(used > Some(1.0), "{used:?}");
}

#[test]
fn a_capture_from_another_place_leaves_the_camera_and_the_mode_alone() {
    let Some(mut studio) = Studio::open(SCENE, (192, 128)) else {
        return;
    };
    studio.frames(3);
    let view = |x: f64, y: f64, z: f64, to_x: f64| {
        json_object! {
            "Position": vec![Json::from(x), y.into(), z.into()],
            "LookAt": vec![Json::from(to_x), 1.0.into(), 0.0.into()],
        }
    };
    let capture = |studio: &mut Studio, name: &str, view: Option<Json>| {
        let mut params = json_object! { "Path": format!("capture/{name}.png") };
        if let Some(view) = view {
            params.set("View", view);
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
    assert_eq!(
        metadata.get("View").to_compact_text(),
        side.to_compact_text()
    );
    assert_near(metadata.get("DrawnCamera").get("Position").at(0), 6.0, 1e-9);
    let params = json_object! { "Path": "capture/side.png", "LoadScene": false };
    let restored = studio.run("capture_restore", params);
    let mut warnings = restored.get("Warnings").elements().iter();
    assert!(warnings.any(|warning| warning.as_str().unwrap().contains("LookAt")));

    let compare = json_object! {
        "Before": "capture/camera.png", "After": "capture/again.png", "Path": "capture/sheet.png",
    };
    let compared = studio.run("capture_compare", compare);
    let warning = compared.str_or("Warning", "");
    assert!(warning.starts_with("no visible change"), "{warning}");

    let params = json_object! { "VisualizationMode": "BaseColor", "IncludeBase64": true };
    let shown = studio.run("render_capture", params);
    assert_eq!(shown.get("VisualizationMode").as_str(), Some("BaseColor"));
    assert_eq!(shown.find("Path"), Some(&Json::Null));
    assert!(shown.str_or("PngBase64", "").starts_with("iVBORw0KGgo"));
    assert_eq!(shown.get("CenterPixelRgba").elements().len(), 4);
    let shown = studio.run("render_capture", Json::object());
    assert_eq!(shown.get("VisualizationMode").as_str(), Some("Lit"));
    let luminance = shown.get("MeanLuminance").as_f64().unwrap();
    assert!(luminance > 0.0 && luminance < 1.0, "{luminance}");

    let nowhere = json_object! { "View": view(1.0, 1.0, 0.0, 1.0) };
    let refused = studio.refusal("render_capture", nowhere);
    assert!(refused.contains("same point"), "{refused}");
    let position = json_object! { "Position": vec![Json::from(1), 1.into(), 1.into()] };
    let refused = studio.refusal("render_capture", json_object! { "View": position });
    assert!(refused.contains("LookAt"), "{refused}");
    let unknown = json_object! { "VisualizationMode": "Pretty" };
    let refused = studio.refusal("render_capture", unknown);
    assert!(refused.contains("WorldNormal"), "{refused}");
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
    let params = |uuid: &str| json_object! { "Path": "capture/crate.png", "Uuid": uuid };
    let sheet = studio.run("render_turnaround", params(""));
    let views = sheet.get("Views").elements();
    assert_eq!(views.len(), 6);
    assert_eq!(views[1].get("Name").as_str(), Some("front"));
    assert!(views[1].get("Position").at(2).as_f64().unwrap() < -1.0);
    assert_near(sheet.get("BoundsMax").at(1), 1.5, 1e-6);
    let picture = studio.picture("crate.png");
    assert_eq!((picture.width, picture.height), (384, 256));
    assert_eq!(studio.camera(), camera);
    assert!(*shows_cameras(&mut studio));

    let outside = json_object! { "Path": "../crate.png" };
    studio.refusal("render_turnaround", outside);
    let stranger = Uuid::new_random().to_string();
    let refused = studio.refusal("render_turnaround", params(&stranger));
    assert!(refused.contains("no alive entity"), "{refused}");
    studio.run("scene_load", json_object! { "Path": SCENE });
    let refused = studio.refusal("render_turnaround", params(""));
    assert!(refused.contains("'Uuid'"), "{refused}");
}

#[test]
fn a_thumbnail_frames_a_prefab_and_leaves_the_world_as_it_was() {
    let Some(mut studio) = Studio::open(THUMBNAIL_SCENE, (128, 128)) else {
        return;
    };
    let (camera, entities) = (studio.camera(), studio.entities());
    let params = |prefab: &str| {
        json_object! {
            "Prefab": format!("game://prefabs/{prefab}.prefab.json"),
            "Path": format!("capture/thumbnails/{prefab}.png"),
        }
    };
    let framed = studio.run("prefab_thumbnail", params("crate"));
    assert_near(framed.get("BoundsMin").at(1), -0.5, 1e-6);
    assert_near(framed.get("BoundsMax").at(1), 1.5, 1e-6);
    let picture = studio.picture("thumbnails/crate.png");
    assert_eq!((picture.width, picture.height), (128, 128));
    let pixels = picture.rgba8.as_chunks::<4>().0;
    assert_ne!(pixels[64 * 128 + 64], pixels[128 + 1]);

    // A box of 1 m stands for what has no mesh, or none that can be read.
    let bare = studio.run("prefab_thumbnail", params("bare"));
    assert_near(bare.get("BoundsMax").at(1), 0.5, 1e-6);
    let unreadable = studio.run("prefab_thumbnail", params("unreadable"));
    assert_near(unreadable.get("BoundsMin").at(1), -0.5, 1e-6);

    std::fs::create_dir_all(studio.file("taken.png")).unwrap();
    let to = |path: &str| json_object! { "Prefab": CRATE, "Path": path };
    for refused in [
        json_object! { "Prefab": CRATE },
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
        "Path": "capture/sparks.png", "DurationSec": 1.0, "FramesPerSec": 20, "StillCount": 4,
    };
    let recorded = studio.run("render_record", params);
    assert_eq!(recorded.get("Frames").as_u32(), Some(20));
    assert!(recorded.get("VideoPath").is_null());
    let stills = recorded.get("Stills").elements();
    assert_eq!(stills.len(), 4);
    assert_near(stills[3].get("AtSec"), 0.95, 1e-9);
    assert_near(recorded.get("Sound").get("SilentSec"), 1.0, 1e-9);
    assert!(studio.0.commands.runtime().is_paused());
    let sheet = studio.picture("sparks.png");
    assert_eq!((sheet.width, sheet.height), (640, 360));

    // One that the Editor starts takes the frames that the engine draws anyway.
    let commands = &mut studio.0.commands;
    commands
        .start_recording("capture/queued.png", recording(6, 2))
        .unwrap();
    let other = json_object! { "Path": "capture/other.png" };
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
    assert_eq!(ended.get("Frames").as_u32(), Some(13));
    assert_eq!(ended.get("Stills").elements().len(), 2);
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
    write_wav_pcm16(&file, &samples.collect::<Vec<_>>()).unwrap();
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
    let video = json_object! { "Path": "capture/tone.mp4", "DurationSec": 1.0, "StillCount": 2 };
    if !has_ffmpeg {
        let refused = studio.refusal("render_record", video.clone());
        assert!(refused.contains("ffmpeg"), "{refused}");
    }
    let sheet = json_object! { "Path": "capture/tone.png", "DurationSec": 1.0, "StillCount": 2 };
    let heard = studio.run("render_record", if has_ffmpeg { video } else { sheet });
    let sound = heard.get("Sound");
    assert_near(sound.get("PeakDb"), -6.0, 0.5);
    assert_near(sound.get("Balance"), -1.0, 0.02);
    assert_near(sound.get("SilentSec"), 0.5, 0.26);
    assert!(sound.get("MiddleShare").as_f64().unwrap() > 0.5);
    assert_eq!(sound.get("Levels").elements().len(), 4);
    if !has_ffmpeg {
        return;
    }

    let bytes = std::fs::read(studio.file("tone.mp4")).unwrap();
    let has = |name: &[u8]| bytes.windows(name.len()).any(|part| part == name);
    assert!(has(b"mp4a") && has(b"avc1"));
    let mut left = std::fs::read_dir(studio.file("")).unwrap().count();
    assert_eq!(left, 2, "the video and its sheet");
    let moment = json_object! { "Path": "capture/tone.mp4", "AtSec": 0.2 };
    let read = studio.run("capture_read", moment);
    assert_near(read.get("Metadata").get("AtSec"), 0.2, 1e-9);
    assert!(read.get("Metadata").get("DrawnCamera").is_object());

    // A folder where the video should go.
    std::fs::create_dir_all(studio.file("taken.mp4/inside")).unwrap();
    let taken = json_object! { "Path": "capture/taken.mp4", "DurationSec": 0.1, "StillCount": 1 };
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
