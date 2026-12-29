use plana_core::angle::Degrees;
use plana_core::asset_path::SequencePath;
use plana_core::json::Json;
use plana_core::math::WorldPosition;
use plana_world::components::{
    Camera, Projection, SequencePlayer, SequencePlayerRuntime, Transform,
};
use plana_world::entity::EntityId;

use crate::arena::{Play, write, write_text};

const SCENE_PATH: &str = "game://scenes/cutscene.scene.json";
const SCENE: &str = r#"{"schema_version": 5, "scene_name": "cutscene", "entities": [
    {"name": "ShotCamera", "components": {
        "Transform": {"position": [9.0, 9.0, 9.0]},
        "Camera": {"is_active": false, "order": 1}, "Projection": {"fov_y_deg": 45.0}}},
    {"name": "Ball", "components": {
        "Transform": {"position": [0.0, 5.0, 0.0]}, "RigidBody": {}, "Collider": {}}},
    {"name": "Cutscene", "components": {
        "Transform": {"position": [0.0, 0.0, 2.0]},
        "SequencePlayer": {
            "sequence": "game://sequences/cutscene.sequence.json", "bindings": {"Camera": "ShotCamera"}}}}]}"#;

// Two shots of one second, and an actor that only the game spawns.
const SEQUENCE: &str = r#"{"schema_version": 1, "tracks": [
    {"name": "Camera", "type": "Camera", "keys": [
        {"time_sec": 0.0, "position": [0, 1, 0], "fov_y_deg": 30},
        {"time_sec": 1.0, "position": [2, 1, 0], "fov_y_deg": 30},
        {"time_sec": 1.0, "position": [0, 3, 0], "fov_y_deg": 60},
        {"time_sec": 2.0, "position": [0, 5, 0], "fov_y_deg": 60}]},
    {"name": "Actor", "type": "Animation", "clip": "engine://missing/clip",
     "preview_prefab": "game://prefabs/actor.prefab.json"}]}"#;
const ACTOR: &str = r#"{"schema_version": 5, "scene_name": "actor", "entities": [
    {"name": "Actor", "components": {"Transform": {}}}]}"#;
const CAMERA_ONLY: &str = r#"{"schema_version": 1, "tracks": [
    {"name": "Camera", "type": "Camera", "keys": [
        {"time_sec": 0.0, "position": [0, 1, 0]}, {"time_sec": 1.0, "position": [2, 1, 0]}]}]}"#;
const AUTHORED: WorldPosition = WorldPosition::new(9.0, 9.0, 9.0);

fn editor(sequence: &str) -> Play {
    let mut play = Play::with(|config| config.scene = None);
    let scene = Json::parse(SCENE.as_bytes()).unwrap();
    write(&play.disk.game(), "scenes/cutscene.scene.json", &scene);
    write_text(&play, "game://sequences/cutscene.sequence.json", sequence);
    write_text(&play, "game://prefabs/actor.prefab.json", ACTOR);
    play.load_scene(SCENE_PATH).unwrap();
    play.set_paused(true);
    play.frames(2);
    play
}

impl Play {
    fn named(&self, name: &str) -> EntityId {
        self.world.find_by_name(name).unwrap()
    }
    fn has_actor(&self) -> bool {
        self.world.find_by_name("Actor").is_some()
    }
    fn place(&self, name: &str) -> WorldPosition {
        self.world.expect::<Transform>(self.named(name)).position
    }
    fn is_shot_shown(&self) -> bool {
        self.world
            .expect::<Camera>(self.named("ShotCamera"))
            .is_active
    }
    fn cutscene(&self) -> &SequencePlayerRuntime {
        self.world.expect(self.named("Cutscene"))
    }
    fn try_show(&mut self, time_sec: Option<f64>, playing: bool) -> bool {
        let player = self.world.entities().uuid(self.named("Cutscene")).unwrap();
        self.preview_sequence(player, time_sec, playing).is_ok()
    }
    fn show(&mut self, time_sec: Option<f64>, playing: bool) {
        assert!(self.try_show(time_sec, playing));
        self.frames(1);
    }
    fn shown_sec(&self) -> f64 {
        self.sequence_preview().unwrap().time_sec
    }
}

fn is_near(a: f64, b: f64, margin: f64) -> bool {
    (a - b).abs() <= margin
}

#[test]
fn any_moment_is_shown_without_starting_the_play() {
    let mut play = editor(SEQUENCE);
    play.show(Some(0.5), false);
    assert!(is_near(play.place("ShotCamera").x, 1.0, 1e-5));
    assert!(play.is_shot_shown());
    play.show(Some(1.5), false);
    assert!(is_near(play.place("ShotCamera").y, 4.0, 1e-5));
    play.show(Some(0.5), false);
    let shot = play.place("ShotCamera");
    assert!(is_near(shot.x, 1.0, 1e-5) && is_near(shot.y, 1.0, 1e-5));
    play.frames(20);
    assert_eq!(play.shown_sec(), 0.5);
    assert_eq!(play.place("Ball").y, 5.0);
    let nobody = play.world.entities().uuid(play.named("Ball")).unwrap();
    assert!(play.preview_sequence(nobody, Some(0.5), false).is_err());
}

#[test]
fn stopping_a_preview_puts_back_what_it_moved_and_keeps_the_edits() {
    let mut play = editor(SEQUENCE);
    play.show(Some(1.5), false);
    assert!(play.has_actor());
    let ball = play.named("Ball");
    let (world, edits) = play.world_and_edits();
    let mut place = world.get_mut::<Transform>(ball).unwrap();
    place.edit(|place| place.position.y = 6.0);
    edits.record_fields(world, ball, "Transform", &["position"]);

    assert!(play.stop_play().unwrap().is_some());
    assert_eq!(play.sequence_preview(), None);
    assert_eq!(play.place("ShotCamera"), AUTHORED);
    let shot = play.named("ShotCamera");
    assert_eq!(
        play.world.expect::<Projection>(shot).fov_y_deg,
        Degrees(45.0)
    );
    assert!(!play.is_shot_shown() && !play.has_actor());
    assert_eq!(play.place("Ball").y, 6.0);
    assert_eq!(play.scene_edits().len(), 1);
    assert_eq!(play.stop_play().unwrap(), None);
}

#[test]
fn a_playing_preview_moves_only_the_cutscene_and_leaves_its_last_picture() {
    let mut play = editor(CAMERA_ONLY);
    play.show(Some(0.0), true);
    play.frames(30);
    let is_playing = |play: &Play| play.sequence_preview().unwrap().playing;
    assert!(is_playing(&play));
    assert!(is_near(play.shown_sec(), 0.5, 0.02));
    assert!(is_near(play.place("ShotCamera").x, 1.0, 0.05));
    assert_eq!(play.place("Ball").y, 5.0);

    play.show(None, false);
    let held_sec = play.shown_sec();
    play.frames(10);
    assert_eq!(play.shown_sec(), held_sec);

    play.show(None, true);
    play.frames(60);
    assert!(!is_playing(&play) && play.is_shot_shown());
    assert!(is_near(play.shown_sec(), 1.0, 1e-6));
    assert!(is_near(play.place("ShotCamera").x, 2.0, 1e-5));
}

#[test]
fn play_on_start_can_be_edited_until_the_play_begins() {
    let mut play = editor(CAMERA_ONLY);
    let player = play.named("Cutscene");
    for on in [true, false] {
        play.world
            .get_mut::<SequencePlayer>(player)
            .unwrap()
            .play_on_start = on;
        play.frames(1);
        assert_eq!(play.cutscene().started, on);
    }
    play.set_paused(false);
    play.frames(3);
    assert!(!play.cutscene().started);
}

#[test]
fn another_sequence_plays_from_its_own_start() {
    let mut play = editor(CAMERA_ONLY);
    write_text(&play, "game://sequences/other.sequence.json", CAMERA_ONLY);
    let player = play.named("Cutscene");
    play.world
        .get_mut::<SequencePlayer>(player)
        .unwrap()
        .play_on_start = true;
    play.set_paused(false);
    play.frames(20);
    assert!(play.cutscene().time_sec > 0.2);
    play.world
        .get_mut::<SequencePlayer>(player)
        .unwrap()
        .sequence = Some(SequencePath::new("game://sequences/other.sequence.json"));
    play.frames(1);
    assert!(play.cutscene().time_sec < 0.1 && play.cutscene().playing);
}

#[test]
fn the_play_starts_from_the_scene_and_not_from_the_previewed_moment() {
    let mut play = editor(SEQUENCE);
    play.show(Some(1.5), false);
    play.set_paused(false);
    play.frames(5);
    assert_eq!(play.sequence_preview(), None);
    assert!(!play.is_shot_shown());
    assert_eq!(play.place("ShotCamera"), AUTHORED);
    assert!(play.place("Ball").y < 5.0);
    assert!(!play.try_show(Some(0.5), false));
    play.set_paused(true);
    assert!(!play.try_show(Some(0.5), false));
}

#[test]
fn a_sequence_is_described_by_its_shots() {
    let play = editor(SEQUENCE);
    let info = play.describe_sequence(play.named("Cutscene")).unwrap();
    assert_eq!((info.length_sec, info.tracks.len()), (2.0, 2));
    let shots = &info.tracks[0].spans;
    let second = &shots[1];
    assert_eq!((second.start_sec, second.end_sec), (1.0, 2.0));
    assert_eq!((shots.len(), second.label.as_str()), (2, "2"));
    assert_eq!(play.describe_sequence(play.named("Ball")), None);
}

#[test]
fn a_save_during_a_preview_writes_only_the_edits() {
    let mut play = editor(SEQUENCE);
    play.show(Some(1.5), false);
    play.save_scene(SCENE_PATH).unwrap();
    play.load_scene(SCENE_PATH).unwrap();
    assert_eq!(play.place("ShotCamera"), AUTHORED);
    assert!(!play.has_actor());
}

#[test]
fn a_replay_ends_the_preview() {
    let mut play = editor(CAMERA_ONLY);
    play.set_paused(false);
    play.frames(30);
    let recording = play.build_replay().unwrap();
    play.stop_play().unwrap().unwrap();
    play.show(Some(0.5), false);
    play.start_replay(&recording, None).unwrap();
    play.watch();
    assert_eq!(play.matches_recording(), Some(true));
}
