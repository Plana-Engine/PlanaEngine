//! What pictures and videos tell about the moment they were taken in, and the way back to it.

use std::path::Path;

use log::warn;
use plana_agent::capture_metadata::append_mp4_metadata;
use plana_agent::picture_file::{METADATA_KEY, read_png, read_png_metadata, save_png};
use plana_agent::recording::RecordingMetadata;
use plana_core::asset_path::SequencePath;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::WorldPosition;
use plana_core::uuid::Uuid;
use plana_platform::files::Files as _;
use plana_render::Picture;
use plana_runtime::runtime::CAPTURE_VERSION;
use plana_world::components::{SequencePlayer, SequencePlayerRuntime, Transform};
use plana_world::entity::EntityId;

use crate::engine::TestEngine;

const SCENE: &str = "engine://scenes/capture.scene.json";
const CAMERA: &str = "018f3a10-0000-4000-8000-0000000000d1";
const SHOT: &str = "engine://sequences/held_shot.sequence.json";

struct Stage {
    engine: TestEngine,
    camera: EntityId,
}

impl Stage {
    fn new() -> Self {
        let mut engine = TestEngine::with(|config| {
            let content = config.files.content_root.as_ref().unwrap();
            let write = |path: &str, text: &str| {
                let file = content.join(path);
                std::fs::create_dir_all(file.parent().unwrap()).unwrap();
                std::fs::write(file, text).unwrap();
            };
            write(
                "scenes/capture.scene.json",
                &format!(
                    r#"{{"SchemaVersion": 5, "SceneName": "capture", "Entities": [
                        {{"Uuid": "{CAMERA}", "Name": "ShotCamera", "Components": {{
                            "Transform": {{"Position": [0, 1.5, -4]}}, "Camera": {{"IsActive": true}},
                            "Projection": {{"FovYDeg": 40}}}}}}]}}"#
                ),
            );
            write(
                "sequences/held_shot.sequence.json",
                r#"{"SchemaVersion": 1, "Tracks": [{"Name": "Shot", "Type": "Camera", "Keys": [
                    {"TimeSec": 0, "Position": [0, 1.5, -4]}, {"TimeSec": 10, "Position": [0, 1.5, -4]}]}]}"#,
            );
            config.scene = Some(SCENE.to_owned());
        });
        engine.commands.step_frame().unwrap();
        let mut stage = Self {
            engine,
            camera: EntityId::default(),
        };
        stage.find_camera();
        stage
    }

    fn call(&mut self, name: &str, params: Json) -> Json {
        self.engine.call(name, params).unwrap()
    }
    fn frames(&mut self, count: u32) {
        for _ in 0..count {
            self.engine.commands.step_frame().unwrap();
        }
    }
    /// Again after the scene was loaded.
    fn find_camera(&mut self) {
        let world = &self.engine.commands.runtime().world;
        let uuid = Uuid::parse(CAMERA).unwrap();
        self.camera = world.entities().find_by_uuid(uuid).unwrap();
    }
    fn camera_position(&self) -> WorldPosition {
        let world = &self.engine.commands.runtime().world;
        world.expect::<Transform>(self.camera).position
    }
    fn place(&mut self, entity: EntityId, position: WorldPosition) {
        let world = &mut self.engine.commands.runtime_mut().world;
        let mut transform = world.get_mut::<Transform>(entity).unwrap();
        transform.edit(|transform| transform.position = position);
    }
    fn spawn(&mut self, name: &str, position: WorldPosition) -> EntityId {
        let world = &mut self.engine.commands.runtime_mut().world;
        let at = Transform {
            position,
            ..Transform::default()
        };
        let entity = world.spawn(name);
        world.insert(entity, at);
        entity
    }
    fn metadata(&mut self) -> Json {
        self.engine.commands.runtime_mut().capture_metadata()
    }
    fn save(&self, path: &str, metadata: Option<&Json>) {
        let files = self.engine.commands.runtime().files();
        let file = files.resolve_mounted_write_path(path).unwrap();
        save_png(&file, &small_picture(), metadata).unwrap();
    }
}

fn small_picture() -> Picture {
    let bytes = (0..32_u8).map(|index| if index % 4 == 3 { 255 } else { index * 7 });
    Picture {
        width: 4,
        height: 2,
        rgba8: bytes.collect(),
    }
}

fn number(value: &Json) -> f64 {
    value.as_f64().expect("a number")
}

#[test]
fn a_png_keeps_its_metadata_and_its_pixels() {
    let folder = tempfile::tempdir().unwrap();
    let file = folder.path().join("new/picture.png");
    let metadata = json_object! { "Scene": "game://scenes/무대.scene.json" };
    save_png(&file, &small_picture(), Some(&metadata)).unwrap();
    let text = read_png_metadata(&file).unwrap();
    assert_eq!(text, Some(metadata.to_canonical_text()));
    assert_eq!(read_png(&file).unwrap(), small_picture());

    save_png(&file, &small_picture(), None).unwrap();
    assert_eq!(read_png_metadata(&file).unwrap(), None);

    let write_metadata_last = |file: &Path| {
        let mut encoder = png::Encoder::new(std::fs::File::create(file).unwrap(), 1, 1);
        encoder.set_color(png::ColorType::Rgb);
        let mut writer = encoder.write_header().unwrap();
        writer.write_image_data(&[10, 20, 30]).unwrap();
        let text = png::text_metadata::ITXtChunk::new(METADATA_KEY, "{}");
        writer.write_text_chunk(&text).unwrap();
    };
    write_metadata_last(&file);
    let text = read_png_metadata(&file).unwrap();
    assert_eq!(text.as_deref(), Some("{}"));
    assert_eq!(read_png(&file).unwrap().rgba8, [10, 20, 30, 255]);

    std::fs::write(&file, "not a png").unwrap();
    assert!(read_png_metadata(&file).is_err());
}

#[test]
fn restoring_a_capture_puts_the_camera_the_tuning_and_the_scene_back() {
    const PATH: &str = "capture/moment.png";
    let mut stage = Stage::new();
    let render = |tone_mapper: &str, mode: &str| {
        let patch = json_object! { "ToneMapper": tone_mapper, "VisualizationMode": mode };
        json_object! { "Domain": "render", "Patch": patch }
    };
    let captured_place = WorldPosition::new(3.0, 2.0, 1.0);
    stage.place(stage.camera, captured_place);
    stage.call("tuning_patch", render("Aces", "WorldNormal"));
    stage.frames(3);

    let metadata = stage.metadata();
    assert_eq!(metadata.get("Scene").as_str(), Some(SCENE));
    assert_eq!(metadata.find("GameModule"), Some(&Json::Null));
    assert_eq!(metadata.get("FixedTickHz").as_u32(), Some(60));
    let ticks = stage.engine.commands.runtime().tick();
    assert_eq!(metadata.get("SimTick").as_u64(), Some(ticks));
    let camera = metadata.get("Camera");
    assert_eq!(camera.get("Uuid").as_str(), Some(CAMERA));
    assert_eq!(camera.get("Name").as_str(), Some("ShotCamera"));
    let components = camera.get("Components");
    let names: Vec<_> = components.members().keys().collect();
    assert_eq!(names, ["Camera", "Projection", "Transform"]);
    let drawn = metadata.get("DrawnCamera");
    assert!((number(drawn.get("FovYDeg")) - 40.0).abs() < 1e-4);
    assert_eq!(
        drawn.get("Position"),
        components.get("Transform").get("Position")
    );
    let tuning = metadata.get("Tuning");
    assert!(tuning.get("spring_bone").contains("ReferenceRateHz"));
    stage.save(PATH, Some(&metadata));

    let path = || json_object! { "Path": PATH };
    let read = stage.call("capture_read", path());
    let as_written = Json::parse(metadata.to_canonical_text().as_bytes()).unwrap();
    assert_eq!(*read.get("Metadata"), as_written);

    stage.place(stage.camera, WorldPosition::new(-9.0, 0.0, 9.0));
    stage.call("tuning_patch", render("Neutral", "Lit"));
    let restored = stage.call("capture_restore", path());
    for key in [
        "SceneLoaded",
        "CameraRestored",
        "SameCommit",
        "SameConfig",
        "SameTickRate",
    ] {
        assert_eq!(restored.get(key).as_bool(), Some(true), "{key}");
    }
    assert_eq!(restored.get("CameraUuid").as_str(), Some(CAMERA));
    assert!(restored.get("Warnings").is_empty());
    let look_at = restored.get("DrawnView").get("LookAt");
    assert_eq!(number(look_at.at(0)), 3.0);

    stage.find_camera();
    assert_eq!(stage.camera_position(), captured_place);
    let now = stage.metadata();
    let render_now = now.get("Tuning").get("render");
    assert_eq!(render_now, tuning.get("render"));
    assert_eq!(render_now.get("ToneMapper").as_str(), Some("Aces"));
    let runtime = stage.engine.commands.runtime();
    assert!(runtime.scene_edits().is_empty());

    stage.save(PATH, None);
    let refused = stage.engine.call("capture_restore", path()).unwrap_err();
    assert!(refused.message.contains("plana_capture"), "{refused}");
}

#[test]
fn restoring_seeks_the_sequences_and_tells_what_it_could_not_do() {
    const PATH: &str = "capture/fallback.png";
    let mut stage = Stage::new();
    let sequence = stage.spawn("Sequence", WorldPosition::default());
    let world = &mut stage.engine.commands.runtime_mut().world;
    let player = SequencePlayer {
        sequence: SequencePath::from_text(SHOT),
        play_on_start: true,
        ..SequencePlayer::default()
    };
    world.insert(sequence, player);
    stage.frames(2);

    let mut metadata = stage.metadata();
    assert_eq!(metadata.get("Sequences").elements().len(), 1);
    metadata.entry("Sequences").push(json_object! { "Uuid": 5 });
    let unknown = "018f3a10-0000-4000-8000-0000000000ff";
    metadata.entry("Camera").set("Uuid", unknown);
    stage.save(PATH, Some(&metadata));

    let params = || json_object! { "Path": PATH, "LoadScene": false };
    let restored = stage.call("capture_restore", params());
    assert_eq!(restored.get("SceneLoaded").as_bool(), Some(false));
    assert_eq!(restored.get("SequencesSeeked").as_u32(), Some(1));
    assert!(number(restored.get("FramesStepped")) >= 1.0);
    assert_eq!(restored.get("CameraUuid").as_str(), Some(CAMERA));
    let warnings = restored.get("Warnings").elements();
    assert_eq!(warnings.len(), 2, "{}", restored.to_compact_text());
    let world = &stage.engine.commands.runtime().world;
    let run = world.expect::<SequencePlayerRuntime>(sequence);
    assert!(run.started && !run.playing);

    metadata.set("Version", CAPTURE_VERSION + 1);
    stage.save(PATH, Some(&metadata));
    let refused = stage.engine.call("capture_restore", params()).unwrap_err();
    assert!(refused.message.contains("not supported"), "{refused}");
}

#[test]
fn a_recording_tells_any_of_its_moments_and_plays_again() {
    const VIDEO: &str = "capture/play.mp4";
    const FRAMES: u32 = 10;
    let mut stage = Stage::new();
    let crate_at = |height| WorldPosition::new(5.0, height, 0.0);
    let moving = stage.spawn("Crate", crate_at(0.0));
    stage.spawn("Rock", WorldPosition::default());
    let gone = stage.spawn("Bubble", WorldPosition::default());
    stage.frames(1);

    let mut recorded = RecordingMetadata::new(&stage.engine.commands, 20);
    for frame in 0..FRAMES {
        stage.place(stage.camera, WorldPosition::new(frame.into(), 1.5, -4.0));
        if frame == 5 {
            stage.place(moving, crate_at(3.0));
            let world = &mut stage.engine.commands.runtime_mut().world;
            world.despawn(gone);
            warn!("the crate jumped");
        }
        stage.frames(1);
        recorded.add_frame(&mut stage.engine.commands, frame + 1 == FRAMES);
    }
    let metadata = recorded.build(stage.engine.commands.runtime());

    let files = stage.engine.commands.runtime().files();
    files.write(VIDEO, "\0\0\0\x0cftypisom").unwrap();
    let read = |stage: &mut Stage, at_sec: f64| {
        let params = json_object! { "Path": VIDEO, "AtSec": at_sec };
        let answer = stage.engine.call("capture_read", params)?;
        plana_core::error::Result::Ok(answer.get("Metadata").clone())
    };
    let error = read(&mut stage, 0.0).unwrap_err();
    assert!(error.message.contains("plana_capture"), "{error}");
    let files = stage.engine.commands.runtime().files();
    let file = files.find_mounted_loose_file(VIDEO).unwrap();
    append_mp4_metadata(&file, &metadata).unwrap();

    let entity = |moment: &Json, name: &str| {
        let mut entities = moment.get("Entities").elements().iter();
        let found = entities.find(|entity| entity.get("Name").as_str() == Some(name));
        found.map(|entity| number(entity.get("Position").at(1)))
    };
    let early = read(&mut stage, 0.11).unwrap();
    assert_eq!(early.get("AtSec").as_f64(), Some(0.1));
    let transform = early.get("Camera").get("Components").get("Transform");
    assert_eq!(number(transform.get("Position").at(0)), 2.0);
    assert_eq!(entity(&early, "Crate"), Some(0.0));
    let late = read(&mut stage, 99.0).unwrap();
    assert_eq!(entity(&late, "Crate"), Some(3.0));
    // Only what moves at some time is told.
    assert_eq!(entity(&late, "Rock"), None);
    let recording = late.get("Recording");
    assert_eq!(recording.get("Moments").as_u32(), Some(6));
    let moments = metadata.get("Recording").get("Moments").elements();
    let gone: Vec<_> = moments.iter().map(|m| m.contains("EntitiesGone")).collect();
    assert_eq!(gone, [false, false, false, true, false, false]);
    assert!(number(late.get("FrameMs")) > 0.0);
    let jumped = recording.get("Log").elements().iter();
    let mut jumped = jumped.filter(|line| line.str_or("Message", "") == "the crate jumped");
    assert_eq!(jumped.next().unwrap().get("AtSec").as_f64(), Some(0.25));

    let moment = json_object! { "Path": VIDEO, "AtSec": 0.2, "LoadScene": false };
    stage.call("capture_restore", moment);
    assert_eq!(stage.camera_position().x, 4.0);

    let play = json_object! { "Path": VIDEO, "RunToEnd": true };
    let played = stage.call("replay_play", play);
    assert_eq!(played.get("TickCount").as_u32(), Some(12));
    let status = played.get("Status");
    assert_eq!(status.get("Phase").as_str(), Some("finished"));
}
