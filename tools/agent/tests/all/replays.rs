//! Seeing a play again: replay files, rewinds, Stop and one moment of a cutscene.

use plana_world::components::Transform;
use serde_json::{Value, json};

use crate::yard::{MOVER, POST, YARD, Yard, count, text};

const FILE: &str = "capture://replays/play.replay.json";
const TICKS: u64 = 60;

fn inspect(yard: &mut Yard) -> Value {
    yard.run("replay_inspect", json!({}))
}
fn hash(yard: &Yard) -> String {
    yard.runtime().simulation_state_hash()
}
/// A saved play with an unsaved edit in it, and the state it ended in.
fn recorded() -> (Yard, String) {
    let mut yard = Yard::with_mover();
    yard.move_to(POST, 5.0);
    yard.step(TICKS);
    let end = hash(&yard);
    let status = inspect(&mut yard);
    assert_eq!(status["phase"], "idle");
    assert_eq!(status["recording"]["tick_count"], TICKS);
    assert_eq!(status["recording"]["unreplayable_changes"], json!([]));
    let saved = yard.run("replay_save", json!({ "path": FILE }));
    assert_eq!(saved["path"], FILE);
    assert_eq!(saved["scene_path"], YARD);
    assert_eq!(saved["tick_count"], TICKS);
    assert_eq!(saved["truncated"], false);
    assert_eq!(saved["end_state_hash"], end);
    (yard, end)
}

#[test]
fn a_replay_ends_in_the_recorded_state() {
    let (mut yard, end) = recorded();
    yard.step(30);
    assert_ne!(hash(&yard), end);
    let params = json!({ "path": FILE, "run_to_end": true });
    let played = yard.run("replay_play", params);
    assert_eq!(played["tick_count"], TICKS);
    assert_eq!(played["warnings"], json!([]));
    assert_eq!(played["status"]["phase"], "finished");
    assert_eq!(played["status"]["result"]["matches"], true);
    assert_eq!(hash(&yard), end);
    assert_eq!(yard.x_of(POST), 5.0);
    // The scene file still does not have the edit.
    assert!(yard.has_edits());
    assert!(yard.runtime().is_paused());
}

#[test]
fn the_last_seconds_of_a_replay_are_watched_at_the_speed_of_play() {
    let (mut yard, _) = recorded();
    let params = json!({ "path": FILE, "watch_last_sec": 0.5 });
    let watched = yard.run("replay_play", params);
    let start = watched["start_tick"].as_u64().unwrap();
    assert_eq!(watched["watch_from_tick"], start + TICKS - 30);
    yard.step(1);
    assert_eq!(inspect(&mut yard)["tick"], TICKS - 30);
    yard.runtime_mut().set_paused(true);
    yard.step(1);
    assert_eq!(inspect(&mut yard)["tick"], TICKS - 30);
    yard.play(40);
    let finished = inspect(&mut yard);
    assert_eq!(finished["phase"], "finished");
    assert_eq!(finished["result"]["matches"], true);
}

#[test]
fn a_running_replay_can_be_stopped() {
    let (mut yard, _) = recorded();
    yard.run("replay_play", json!({ "path": FILE }));
    assert!(yard.runtime().is_replaying());
    assert_eq!(yard.run("replay_stop", json!({}))["stopped"], true);
    assert_eq!(inspect(&mut yard)["phase"], "stopped");
    assert_eq!(yard.run("replay_stop", json!({}))["stopped"], false);
}

#[test]
fn a_replay_needs_a_file_that_it_can_write_and_read() {
    let mut yard = Yard::with_mover();
    let refused = yard.refusal("replay_save", json!({ "path": FILE }));
    assert!(refused.contains("nothing recorded"), "{refused}");
    yard.step(3);
    let missing = "capture://replays/missing.replay.json";
    let both = json!({ "path": missing, "run_to_end": true, "watch_last_sec": 1.0 });
    for (command, params, told) in [
        (
            "replay_save",
            json!({ "path": "capture://replays/x.json" }),
            ".replay.json",
        ),
        (
            "replay_save",
            json!({ "path": "C:/x.replay.json" }),
            "writable",
        ),
        ("replay_play", both, "not both"),
        (
            "replay_play",
            json!({ "path": missing }),
            "not an existing file",
        ),
    ] {
        let refused = yard.refusal(command, params);
        assert!(refused.contains(told), "{refused}");
    }
    let picked = yard.run("replay_save", json!({}));
    let picked = text(&picked["path"]);
    assert!(picked.starts_with("capture/replays/replay_"), "{picked}");
    assert!(yard.runtime().files().exists(picked));
}

#[test]
fn a_rewind_shows_an_earlier_moment_and_stop_the_start() {
    let mut yard = Yard::with_mover();
    yard.runtime_mut().set_paused(true);
    yard.step(2);
    let refused = yard.refusal("sim_rewind", json!({ "time_sec": 0.0 }));
    assert!(refused.contains("nothing to rewind"), "{refused}");
    let stopped = yard.run("sim_stop", json!({}));
    assert_eq!(stopped["stopped"], false);

    yard.play(60);
    let end = yard.x_of(MOVER);
    let rewound = yard.run("sim_rewind", json!({ "time_sec": 0.5 }));
    assert_eq!(rewound["simulation_paused"], true);
    assert_eq!(rewound["warnings"], json!([]));
    assert!((rewound["time_sec"].as_f64().unwrap() - 0.5).abs() < 0.02);
    assert!((rewound["length_sec"].as_f64().unwrap() - 1.0).abs() < 0.02);
    assert!(yard.x_of(MOVER) > 0.0 && yard.x_of(MOVER) < end);

    yard.move_to(POST, 5.0);
    let stopped = yard.run("sim_stop", json!({}));
    assert_eq!(stopped["stopped"], true);
    assert_eq!(stopped["scene_path"], YARD);
    assert_eq!(stopped["unsaved_scene_edit_entities"], 1);
    assert_eq!(stopped["discarded_edited_entities"], 0);
    assert_eq!(count(&stopped["skipped_edit_entities"]), 0);
    assert_eq!(yard.x_of(MOVER), 0.0);
    assert_eq!(yard.x_of(POST), 5.0);
}

#[test]
fn a_moment_of_a_cutscene_is_shown_without_starting_the_game() {
    let sequence = "game://sequences/cutscene.sequence.json";
    let mut yard = Yard::of_scene(&json!({ "schema_version": 5, "entities": [
        { "uuid": POST, "name": "ShotCamera", "components": {
            "Transform": { "position": [9.0, 9.0, 9.0] }, "Camera": {}, "Projection": {},
        } },
        { "uuid": MOVER, "name": "Cutscene", "components": { "Transform": {}, "SequencePlayer": {
            "sequence": sequence, "bindings": { "Camera": "ShotCamera" },
        } } },
    ] }));
    let keys = json!([
        { "time_sec": 0.0, "position": [0, 1, 0] }, { "time_sec": 2.0, "position": [4, 1, 0] },
    ]);
    let track = json!({ "name": "Camera", "type": "Camera", "keys": keys });
    let file = json!({ "schema_version": 1, "tracks": [track] });
    yard.write(sequence, &file);
    yard.reopen();
    yard.step(1);

    let show =
        |time_sec, playing| json!({ "uuid": "Cutscene", "time_sec": time_sec, "playing": playing });
    let shown = yard.run("sequence_preview", show(1.0, false));
    let expected =
        json!({ "time_sec": 1.0, "length_sec": 2.0, "playing": false, "clips_ready": true });
    assert_eq!(shown, expected);
    let camera_x = |yard: &Yard| {
        yard.world()
            .expect::<Transform>(yard.entity(POST))
            .position
            .x
    };
    assert!((camera_x(&yard) - 2.0).abs() < 1e-4);
    assert!(!yard.runtime().has_play_started());
    assert!(!yard.has_edits());

    yard.run("sequence_preview", show(1.0, true));
    yard.step(10);
    assert!(camera_x(&yard) > 2.1);
    yard.stop();
    assert_eq!(camera_x(&yard), 9.0);
    yard.play(1);
    yard.refusal("sequence_preview", show(1.0, false));
}
