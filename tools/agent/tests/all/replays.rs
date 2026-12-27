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
    assert_eq!(status["Phase"], "idle");
    assert_eq!(status["Recording"]["TickCount"], TICKS);
    assert_eq!(status["Recording"]["UnreplayableChanges"], json!([]));
    let saved = yard.run("replay_save", json!({ "Path": FILE }));
    assert_eq!(saved["Path"], FILE);
    assert_eq!(saved["ScenePath"], YARD);
    assert_eq!(saved["TickCount"], TICKS);
    assert_eq!(saved["Truncated"], false);
    assert_eq!(saved["EndStateHash"], end);
    (yard, end)
}

#[test]
fn a_replay_ends_in_the_recorded_state() {
    let (mut yard, end) = recorded();
    yard.step(30);
    assert_ne!(hash(&yard), end);
    let params = json!({ "Path": FILE, "RunToEnd": true });
    let played = yard.run("replay_play", params);
    assert_eq!(played["TickCount"], TICKS);
    assert_eq!(played["Warnings"], json!([]));
    assert_eq!(played["Status"]["Phase"], "finished");
    assert_eq!(played["Status"]["Result"]["Matches"], true);
    assert_eq!(hash(&yard), end);
    assert_eq!(yard.x_of(POST), 5.0);
    // As after a reload.
    assert!(!yard.has_edits());
    assert!(yard.runtime().is_paused());
}

#[test]
fn the_last_seconds_of_a_replay_are_watched_at_the_speed_of_play() {
    let (mut yard, _) = recorded();
    let params = json!({ "Path": FILE, "WatchLastSec": 0.5 });
    let watched = yard.run("replay_play", params);
    let start = watched["StartTick"].as_u64().unwrap();
    assert_eq!(watched["WatchFromTick"], start + TICKS - 30);
    yard.step(1);
    assert_eq!(inspect(&mut yard)["Tick"], TICKS - 30);
    yard.runtime_mut().set_paused(true);
    yard.step(1);
    assert_eq!(inspect(&mut yard)["Tick"], TICKS - 30);
    yard.play(40);
    let finished = inspect(&mut yard);
    assert_eq!(finished["Phase"], "finished");
    assert_eq!(finished["Result"]["Matches"], true);
}

#[test]
fn a_running_replay_can_be_stopped() {
    let (mut yard, _) = recorded();
    yard.run("replay_play", json!({ "Path": FILE }));
    assert!(yard.runtime().is_replaying());
    assert_eq!(yard.run("replay_stop", json!({}))["Stopped"], true);
    assert_eq!(inspect(&mut yard)["Phase"], "stopped");
    assert_eq!(yard.run("replay_stop", json!({}))["Stopped"], false);
}

#[test]
fn a_replay_needs_a_file_that_it_can_write_and_read() {
    let mut yard = Yard::with_mover();
    let refused = yard.refusal("replay_save", json!({ "Path": FILE }));
    assert!(refused.contains("nothing recorded"), "{refused}");
    yard.step(3);
    let missing = "capture://replays/missing.replay.json";
    let both = json!({ "Path": missing, "RunToEnd": true, "WatchLastSec": 1.0 });
    for (command, params, told) in [
        (
            "replay_save",
            json!({ "Path": "capture://replays/x.json" }),
            ".replay.json",
        ),
        (
            "replay_save",
            json!({ "Path": "C:/x.replay.json" }),
            "writable",
        ),
        ("replay_play", both, "not both"),
        (
            "replay_play",
            json!({ "Path": missing }),
            "not an existing file",
        ),
    ] {
        let refused = yard.refusal(command, params);
        assert!(refused.contains(told), "{refused}");
    }
    let picked = yard.run("replay_save", json!({}));
    let picked = text(&picked["Path"]);
    assert!(picked.starts_with("capture/replays/replay_"), "{picked}");
    assert!(yard.runtime().files().exists(picked));
}

#[test]
fn a_rewind_shows_an_earlier_moment_and_stop_the_start() {
    let mut yard = Yard::with_mover();
    yard.runtime_mut().set_paused(true);
    yard.step(2);
    let refused = yard.refusal("sim_rewind", json!({ "TimeSec": 0.0 }));
    assert!(refused.contains("nothing to rewind"), "{refused}");
    let stopped = yard.run("sim_stop", json!({}));
    assert_eq!(stopped["Stopped"], false);

    yard.play(60);
    let end = yard.x_of(MOVER);
    let rewound = yard.run("sim_rewind", json!({ "TimeSec": 0.5 }));
    assert_eq!(rewound["SimulationPaused"], true);
    assert_eq!(rewound["Warnings"], json!([]));
    assert!((rewound["TimeSec"].as_f64().unwrap() - 0.5).abs() < 0.02);
    assert!((rewound["LengthSec"].as_f64().unwrap() - 1.0).abs() < 0.02);
    assert!(yard.x_of(MOVER) > 0.0 && yard.x_of(MOVER) < end);

    yard.move_to(POST, 5.0);
    let stopped = yard.run("sim_stop", json!({}));
    assert_eq!(stopped["Stopped"], true);
    assert_eq!(stopped["ScenePath"], YARD);
    assert_eq!(stopped["UnsavedSceneEditEntities"], 1);
    assert_eq!(stopped["DiscardedEditedEntities"], 0);
    assert_eq!(count(&stopped["SkippedEditEntities"]), 0);
    assert_eq!(yard.x_of(MOVER), 0.0);
    assert_eq!(yard.x_of(POST), 5.0);
}

#[test]
fn a_moment_of_a_cutscene_is_shown_without_starting_the_game() {
    let sequence = "game://sequences/cutscene.sequence.json";
    let mut yard = Yard::of_scene(&json!({ "SchemaVersion": 5, "Entities": [
        { "Uuid": POST, "Name": "ShotCamera", "Components": {
            "Transform": { "Position": [9.0, 9.0, 9.0] }, "Camera": {}, "Projection": {},
        } },
        { "Uuid": MOVER, "Name": "Cutscene", "Components": { "Transform": {}, "SequencePlayer": {
            "Sequence": sequence, "Bindings": { "Camera": "ShotCamera" },
        } } },
    ] }));
    let keys = json!([
        { "TimeSec": 0.0, "Position": [0, 1, 0] }, { "TimeSec": 2.0, "Position": [4, 1, 0] },
    ]);
    let track = json!({ "Name": "Camera", "Type": "Camera", "Keys": keys });
    let file = json!({ "SchemaVersion": 1, "Tracks": [track] });
    yard.write(sequence, &file);
    yard.reopen();
    yard.step(1);

    let show =
        |time_sec, playing| json!({ "Uuid": "Cutscene", "TimeSec": time_sec, "Playing": playing });
    let shown = yard.run("sequence_preview", show(1.0, false));
    let expected =
        json!({ "TimeSec": 1.0, "LengthSec": 2.0, "Playing": false, "ClipsReady": true });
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
