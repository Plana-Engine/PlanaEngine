//! What pictures and videos tell about the moment they were taken in, and the way back to it.

use log::warn;
use plana_agent::capture_metadata::append_mp4_metadata;
use plana_agent::recording::RecordingMetadata;
use plana_core::asset_path::SequencePath;
use plana_core::files::Files as _;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::WorldPosition;
use plana_core::uuid::Uuid;
use plana_pictures::file::save_png;
use plana_render::Picture;
use plana_runtime::runtime::CAPTURE_VERSION;
use plana_world::components::{SequencePlayer, SequencePlayerRuntime, Transform};
use plana_world::entity::EntityId;

use crate::engine::TestEngine;

const SCENE: &str = "engine://scenes/capture.scene.json";
const CAMERA: &str = "018f3a10-0000-4000-8000-0000000000d1";
const SHOT: &str = "engine://sequences/held_shot.sequence.json";

fn find_camera(engine: &TestEngine) -> EntityId {
    let entities = engine.commands.runtime().world.entities();
    let camera = entities.find_by_uuid(Uuid::parse(CAMERA).unwrap());
    camera.unwrap()
}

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
                r#"{"schema_version": 5, "scene_name": "capture"}"#,
            );
            write(
                "scenes/capture.scene/ShotCamera.entity.json",
                &format!(
                    r#"{{"entities": [
                        {{"uuid": "{CAMERA}", "name": "ShotCamera", "components": {{
                            "Transform": {{"position": [0, 1.5, -4]}}, "Camera": {{"is_active": true}},
                            "Projection": {{"fov_y_deg": 40}}}}}}]}}"#
                ),
            );
            write(
                "sequences/held_shot.sequence.json",
                r#"{"schema_version": 1, "tracks": [{"name": "Shot", "type": "Camera", "keys": [
                    {"time_sec": 0, "position": [0, 1.5, -4]}, {"time_sec": 10, "position": [0, 1.5, -4]}]}]}"#,
            );
            config.scene = Some(SCENE.to_owned());
        });
        engine.commands.step_frame().unwrap();
        Self {
            camera: find_camera(&engine),
            engine,
        }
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
        self.camera = find_camera(&self.engine);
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
fn restoring_a_capture_puts_the_camera_the_tuning_and_the_scene_back() {
    const PATH: &str = "capture/moment.png";
    let mut stage = Stage::new();
    let render = |tone_mapper: &str, mode: &str| {
        let patch = json_object! { "tone_mapper": tone_mapper, "visualization_mode": mode };
        json_object! { "domain": "render", "patch": patch }
    };
    let captured_place = WorldPosition::new(3.0, 2.0, 1.0);
    stage.place(stage.camera, captured_place);
    stage.call("tuning_patch", render("Aces", "WorldNormal"));
    stage.frames(3);

    let metadata = stage.metadata();
    assert_eq!(metadata["scene"].as_str(), Some(SCENE));
    assert_eq!(metadata.get("game_module"), Some(&Json::Null));
    assert_eq!(metadata["fixed_tick_hz"].as_u32(), Some(60));
    let ticks = stage.engine.commands.runtime().tick();
    assert_eq!(metadata["sim_tick"].as_u64(), Some(ticks));
    let camera = &metadata["camera"];
    assert_eq!(camera["uuid"].as_str(), Some(CAMERA));
    assert_eq!(camera["name"].as_str(), Some("ShotCamera"));
    let components = &camera["components"];
    let names: Vec<_> = components.members().keys().collect();
    assert_eq!(names, ["Camera", "Projection", "Transform"]);
    let drawn = &metadata["drawn_camera"];
    assert!((number(&drawn["fov_y_deg"]) - 40.0).abs() < 1e-4);
    assert_eq!(drawn["position"], components["Transform"]["position"]);
    let tuning = &metadata["tuning"];
    assert!(tuning["spring_bone"].contains("reference_rate_hz"));
    stage.save(PATH, Some(&metadata));

    let path = || json_object! { "path": PATH };
    let read = stage.call("capture_read", path());
    let as_written = Json::parse(metadata.to_canonical_text().as_bytes()).unwrap();
    assert_eq!(read["metadata"], as_written);

    stage.place(stage.camera, WorldPosition::new(-9.0, 0.0, 9.0));
    stage.call("tuning_patch", render("Neutral", "Lit"));
    let restored = stage.call("capture_restore", path());
    for key in [
        "scene_loaded",
        "camera_restored",
        "same_commit",
        "same_config",
        "same_tick_rate",
    ] {
        assert_eq!(restored[key].as_bool(), Some(true), "{key}");
    }
    assert_eq!(restored["camera_uuid"].as_str(), Some(CAMERA));
    assert!(restored["warnings"].is_empty());
    let look_at = &restored["drawn_view"]["look_at"];
    assert_eq!(number(&look_at[0]), 3.0);

    stage.find_camera();
    assert_eq!(stage.camera_position(), captured_place);
    let now = stage.metadata();
    let render_now = &now["tuning"]["render"];
    assert_eq!(render_now, &tuning["render"]);
    assert_eq!(render_now["tone_mapper"].as_str(), Some("Aces"));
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
        sequence: Some(SequencePath::from_text(SHOT)),
        play_on_start: true,
        ..SequencePlayer::default()
    };
    world.insert(sequence, player);
    stage.frames(2);

    let mut metadata = stage.metadata();
    assert_eq!(metadata["sequences"].elements().len(), 1);
    metadata["sequences"].push(json_object! { "uuid": 5 });
    let unknown = "018f3a10-0000-4000-8000-0000000000ff";
    metadata["camera"].set("uuid", unknown);
    stage.save(PATH, Some(&metadata));

    let params = || json_object! { "path": PATH, "load_scene": false };
    let restored = stage.call("capture_restore", params());
    assert_eq!(restored["scene_loaded"].as_bool(), Some(false));
    assert_eq!(restored["sequences_seeked"].as_u32(), Some(1));
    assert!(number(&restored["frames_stepped"]) >= 1.0);
    assert_eq!(restored["camera_uuid"].as_str(), Some(CAMERA));
    let warnings = restored["warnings"].elements();
    assert_eq!(warnings.len(), 2, "{}", restored.to_compact_text());
    let world = &stage.engine.commands.runtime().world;
    let run = world.expect::<SequencePlayerRuntime>(sequence);
    assert!(run.started && !run.playing);

    metadata.set("version", CAPTURE_VERSION + 1);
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
        let params = json_object! { "path": VIDEO, "at_sec": at_sec };
        let answer = stage.engine.call("capture_read", params)?;
        plana_core::error::Result::Ok(answer["metadata"].clone())
    };
    let error = read(&mut stage, 0.0).unwrap_err();
    assert!(error.message.contains("plana_capture"), "{error}");
    let files = stage.engine.commands.runtime().files();
    let file = files.find_mounted_loose_file(VIDEO).unwrap();
    append_mp4_metadata(&file, &metadata).unwrap();

    let entity = |moment: &Json, name: &str| {
        let mut entities = moment["entities"].elements().iter();
        let found = entities.find(|entity| entity["name"].as_str() == Some(name));
        found.map(|entity| number(&entity["position"][1]))
    };
    let early = read(&mut stage, 0.11).unwrap();
    assert_eq!(early["at_sec"].as_f64(), Some(0.1));
    let transform = &early["camera"]["components"]["Transform"];
    assert_eq!(number(&transform["position"][0]), 2.0);
    assert_eq!(entity(&early, "Crate"), Some(0.0));
    let late = read(&mut stage, 99.0).unwrap();
    assert_eq!(entity(&late, "Crate"), Some(3.0));
    // Only what moves at some time is told.
    assert_eq!(entity(&late, "Rock"), None);
    let recording = &late["recording"];
    assert_eq!(recording["moments"].as_u32(), Some(6));
    let moments = metadata["recording"]["moments"].elements();
    let gone: Vec<_> = moments
        .iter()
        .map(|m| m.contains("entities_gone"))
        .collect();
    assert_eq!(gone, [false, false, false, true, false, false]);
    assert!(number(&late["frame_ms"]) > 0.0);
    let jumped = recording["log"].elements().iter();
    let mut jumped = jumped.filter(|line| line.str_or("message", "") == "the crate jumped");
    assert_eq!(jumped.next().unwrap()["at_sec"].as_f64(), Some(0.25));

    let moment = json_object! { "path": VIDEO, "at_sec": 0.2, "load_scene": false };
    stage.call("capture_restore", moment);
    assert_eq!(stage.camera_position().x, 4.0);

    let play = json_object! { "path": VIDEO, "run_to_end": true };
    let played = stage.call("replay_play", play);
    assert_eq!(played["tick_count"].as_u32(), Some(12));
    let status = &played["status"];
    assert_eq!(status["phase"].as_str(), Some("finished"));
}
