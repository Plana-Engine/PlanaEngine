use plana_core::asset_path::ScenePath;
use plana_core::error::Result;
use plana_core::files::Files;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::Vec2;
use plana_core::string_id::StringId;
use plana_gameplay::game_state::SceneLoadRequest;
use plana_input::actions::ResolvedInputActions;
use plana_runtime::config::InputRecording;
use plana_runtime::runtime::{StateDifference, find_state_differences};
use plana_world::scene::edits::SceneEditSet;
use plana_world::time::{FixedTime, FrameTime};
use plana_world::tuning_file::find_unsaved_tuning_fields;

use crate::arena::{ARENA, CAVE, CRATE, POST, Play, TICK_SEC, at, file, uuid, write};

fn warnings(play: &mut Play, recording: &Json) -> String {
    let started = play.start_replay(recording, Some(0.0)).unwrap();
    started.warnings.join("\n")
}
#[track_caller]
fn refused<T>(result: Result<T>, problem: &str) {
    let error = result.err().expect("must be refused");
    assert!(error.message.contains(problem), "{error}");
}
fn with(recording: &Json, change: impl FnOnce(&mut Json)) -> Json {
    let mut changed = recording.clone();
    change(&mut changed);
    changed
}

#[test]
fn a_replay_ends_in_the_recorded_state() {
    let mut play = Play::new();
    refused(play.build_replay(), "nothing recorded yet");
    play.edit_x(CRATE, 6.0);
    play.walk(0, 150);
    let hash = play.simulation_state_hash();
    assert!(hash.starts_with("fnv1a64:"));
    assert_eq!(play.phase(), "idle");
    let recording = play.build_replay().unwrap();
    assert_eq!(recording["schema_version"].as_i64(), Some(7));
    assert_eq!(recording["tick_count"].as_u64(), Some(150));
    assert_eq!(recording.str_or("end_state_hash", ""), hash);
    assert!(recording["unreplayable_changes"].is_empty());
    assert!(recording["tuning"].contains("hero"));

    play.walk(150, 30);
    assert_ne!(play.simulation_state_hash(), hash);
    let started = play.start_replay(&recording, Some(0.0)).unwrap();
    assert_eq!(started.tick_count, 150);
    assert!(started.warnings.is_empty(), "{:?}", started.warnings);
    play.watch();
    assert_eq!(play.phase(), "finished");
    assert_eq!(play.matches_recording(), Some(true));
    assert_eq!(play.simulation_state_hash(), hash);
    assert!(play.is_paused());
    assert_eq!(play.tick(), started.start_tick + 150);
    assert!((play.x_of(CRATE) - 6.0).abs() < 1.0e-9);

    // Another engine, reading the text of the file.
    let text = recording.to_canonical_text();
    let mut other = Play::new();
    other
        .start_replay(&Json::parse(text.as_bytes()).unwrap(), None)
        .unwrap();
    other.watch();
    assert_eq!(other.matches_recording(), Some(true));
    let again = other.build_replay().unwrap();
    assert_eq!(again.str_or("end_state_hash", ""), hash);
    assert_eq!(again["ticks"], recording["ticks"]);
}

#[test]
fn a_replay_that_ends_differently_names_the_fields() {
    let mut play = Play::new();
    play.edit_x(CRATE, 6.0);
    play.walk(0, 60);
    let recording = play.build_replay().unwrap();
    let crate_uuid = uuid(CRATE).to_string();
    let other_end = with(&recording, |file| file.set("end_state_hash", "fnv1a64:0"));
    let mut replay = Play::new();
    replay.start_replay(&other_end, None).unwrap();
    replay.watch();
    assert_eq!(replay.matches_recording(), Some(false));

    let (hash, recorded) = play.simulation_state();
    let (replayed_hash, replayed) = replay.simulation_state();
    assert_eq!(hash, replayed_hash);
    assert_eq!(hash, play.simulation_state_hash());
    let differences_with = |change: &dyn Fn(&mut Json)| {
        let recorded = with(&recorded, |state| change(state.entry_object("entities")));
        find_state_differences(&recorded, &replayed, 10)
    };
    assert_eq!(differences_with(&|_| {}), (0, Vec::new()));

    let (count, differences) = differences_with(&|entities| {
        let entity = entities.entry_object(&crate_uuid);
        let place = entity.entry_object("components").entry_object("Transform");
        let mut moved = place["position"].elements().to_vec();
        moved[0] = 7.5.into();
        place.set("position", moved);
    });
    let uuid_of = |difference: &StateDifference| difference.entity.clone().unwrap().1;
    let number = |value: &Option<Json>| value.as_ref().and_then(Json::as_f64).unwrap();
    assert_eq!(count, 1);
    let first = &differences[0];
    assert_eq!(uuid_of(first), crate_uuid);
    assert_eq!(first.field, "Transform.position[0]");
    assert_eq!(number(&first.recorded), 7.5);
    assert!((number(&first.replayed) - 6.0).abs() < 1.0e-6);

    let (count, new) = differences_with(&|entities| entities.remove(&crate_uuid));
    assert_eq!(count, 1);
    assert_eq!(uuid_of(&new[0]), crate_uuid);
    assert_eq!(new[0].field, "");
    assert!(new[0].recorded.is_none() && new[0].replayed.is_some());
}

#[test]
fn a_replay_file_holds_the_edits_but_not_the_scene() {
    let mut play = Play::new();
    play.edit_x(CRATE, 6.0);
    play.walk(0, 30);
    let recording = play.build_replay().unwrap();
    let text = recording.to_canonical_text();
    assert!(text.contains(&uuid(CRATE).to_string()));
    assert!(!text.contains(&uuid(POST).to_string()), "{text}");

    let path = play.disk.game().join("scenes/arena.scene.json");
    let mut scene = Json::parse(&std::fs::read(&path).unwrap()).unwrap();
    scene.set("scene_name", "Another arena");
    std::fs::write(&path, scene.to_canonical_text()).unwrap();
    let hash = play.simulation_state_hash();
    refused(play.start_replay(&recording, None), "changed since");
    assert_eq!(play.simulation_state_hash(), hash);
}

#[test]
fn edits_that_are_not_saved_stay_so_after_a_replay() {
    let mut play = Play::new();
    play.edit_x(CRATE, 6.0);
    play.walk(0, 30);
    let edits = play.scene_edits().to_json();
    assert!(!play.scene_edits().is_empty());
    for _ in 0..2 {
        let recording = play.build_replay().unwrap();
        play.start_replay(&recording, None).unwrap();
        play.watch();
        assert_eq!(play.matches_recording(), Some(true));
        assert_eq!(play.scene_edits().to_json(), edits);
        // To the very start, from which a new recording begins.
        play.rewind(0.0);
        play.set_paused(false);
        play.walk(0, 5);
    }
}

#[test]
fn a_replay_of_a_scene_made_empty_brings_back_its_entities() {
    let mut play = Play::new();
    let lamp = json_object! {
        "uuid": uuid(77).to_string(), "name": "Lamp", "components": json_object! { "Transform": at(2.0) },
    };
    let spawned = json_object! { "uuid": uuid(77).to_string(), "spawned": true, "header": lamp };
    let edits = json_object! { "entities": vec![spawned] };
    let edits = SceneEditSet::from_json(&edits).unwrap();
    play.open_scene_with_edits(None, edits).unwrap();
    play.set_paused(false);
    play.walk(0, 10);
    let recording = play.build_replay().unwrap();
    let mut other = Play::new();
    other.start_replay(&recording, None).unwrap();
    other.watch();
    assert_eq!(other.matches_recording(), Some(true));
    assert_eq!(other.count_named("Lamp"), 1);
}

#[test]
fn the_end_of_a_replay_can_be_watched_paused_and_stepped() {
    let mut play = Play::new();
    play.walk(0, 100);
    let recording = play.build_replay().unwrap();
    let tick = |play: &Play| play.inspect_replay()["tick"].as_u64().unwrap();

    let started = play.start_replay(&recording, Some(0.5)).unwrap();
    assert_eq!(started.watch_from_tick, started.start_tick + 70);
    play.frames(1);
    assert_eq!(tick(&play), 70);
    play.set_paused(true);
    play.frames(1);
    assert_eq!(tick(&play), 70);
    play.step_while_paused(1);
    play.frames(1);
    assert_eq!(tick(&play), 71);
    play.set_paused(false);
    play.watch();
    assert_eq!(play.matches_recording(), Some(true));

    play.start_replay(&recording, None).unwrap();
    play.stop_replay();
    assert!(!play.is_replaying());
    assert_eq!(play.phase(), "stopped");
}

#[test]
fn a_scene_opened_paused_replays_the_same() {
    let mut play = Play::with(|config| {
        config.headless_clock = plana_runtime::config::HeadlessClock::FrameSec(1.0 / 240.0);
    });
    play.set_paused(true);
    play.frames(16);
    assert_eq!(play.count_named("Hero"), 0);
    play.set_paused(false);
    play.walk(0, 200);
    let recording = play.build_replay().unwrap();
    play.start_replay(&recording, Some(0.0)).unwrap();
    play.watch();
    assert_eq!(play.matches_recording(), Some(true));
}

#[test]
fn a_game_that_records_nothing_plays_the_same_and_has_nothing_to_replay() {
    let mut recorded = Play::new();
    let mut unrecorded = Play::with(|config| config.input_recording = InputRecording::Off);
    for play in [&mut recorded, &mut unrecorded] {
        play.walk(0, 50);
        play.set_speed(5.0);
        play.walk(50, 50);
    }
    assert_eq!(
        recorded.simulation_state_hash(),
        unrecorded.simulation_state_hash()
    );
    assert!(recorded.build_replay().is_ok());
    refused(unrecorded.build_replay(), "does not record input");
    refused(unrecorded.rewind_to(0.5), "nothing to rewind");
    assert_eq!(unrecorded.rewind_position().length_sec, 0.0);
}

#[test]
fn a_replay_of_a_scene_that_the_game_loaded_makes_the_same_entities() {
    let mut play = Play::new();
    play.walk(0, 20);
    play.world.send_request(SceneLoadRequest {
        path: Some(ScenePath::new(ARENA)),
        ..SceneLoadRequest::default()
    });
    play.walk(20, 40);
    let recording = play.build_replay().unwrap();
    // The game goes on counting, so that a link kept from before never finds a new entity.
    assert!(recording["start_uuid_counter"].as_u64().unwrap() > 0);
    let mut other = Play::new();
    other.start_replay(&recording, None).unwrap();
    other.watch();
    assert_eq!(other.matches_recording(), Some(true));
}

#[test]
fn loading_a_scene_stops_a_replay() {
    let mut play = Play::new();
    play.walk(0, 20);
    let recording = play.build_replay().unwrap();

    play.start_replay(&recording, None).unwrap();
    play.set_play_speed(0.5);
    play.frames(1);
    let tick = play.world.resource::<FixedTime>().unwrap().delta_sec;
    let frame = play.world.resource::<FrameTime>().unwrap().game_delta_sec;
    assert!((f64::from(tick) - frame).abs() < 1.0e-6);
    play.load_scene(CAVE).unwrap();
    assert!(!play.is_replaying());

    play.start_replay(&recording, None).unwrap();
    assert!(play.is_replaying());
    play.open_empty_scene("empty").unwrap();
    assert!(!play.is_replaying());
}

#[test]
fn a_replay_changes_the_tuning_again_at_its_tick() {
    let mut play = Play::new();
    play.walk(0, 10);
    play.set_speed(5.0);
    play.walk(10, 10);
    let recording = play.build_replay().unwrap();
    let changes = recording["replayed_changes"].elements();
    assert_eq!(changes.len(), 1);
    assert_eq!(changes[0]["tick"].as_u64(), Some(10));

    play.set_speed(9.0);
    play.start_replay(&recording, None).unwrap();
    assert_eq!(play.speed(), 3.0);
    while play.is_replaying() {
        play.frames(1);
        let next = play.inspect_replay()["tick"].as_u64().unwrap();
        assert_eq!(play.speed(), if next <= 10 { 3.0 } else { 5.0 });
    }
    assert_eq!(play.matches_recording(), Some(true));

    let broken = with(&recording, |file| file.set("replayed_changes", "none"));
    refused(play.start_replay(&broken, None), "replayed_changes");
    let broken = with(&recording, |file| {
        file.set("start_scene_edits", json_object! { "entities": "none" });
    });
    refused(play.start_replay(&broken, None), "start_scene_edits");
    assert_eq!(play.speed(), 5.0);
}

#[test]
fn a_replay_sends_the_requests_from_outside_again() {
    let mut play = Play::new();
    play.walk(0, 10);
    let next = json_object! { "next": "Second" };
    play.send_recorded_request("GameStateChangeRequest", &next)
        .unwrap();
    play.walk(10, 10);
    let recording = play.build_replay().unwrap();
    let change = &recording["replayed_changes"][0];
    assert_eq!(change["tick"].as_u64(), Some(10));
    assert_eq!(change.str_or("request", ""), "GameStateChangeRequest");
    assert!(recording["unreplayable_changes"].is_empty());
    play.start_replay(&recording, None).unwrap();
    play.watch();
    assert_eq!(play.matches_recording(), Some(true));
    assert_eq!(play.state(), "Second");

    let forward = ResolvedInputActions {
        axes_2d: [(StringId::new("move"), Vec2::new(0.0, 1.0))].into(),
        ..ResolvedInputActions::default()
    };
    assert!(play.submit_player_input(1, forward));
    play.set_paused(false);
    play.walk(0, 1);
    let recording = play.build_replay().unwrap();
    let changes = recording["unreplayable_changes"].elements();
    assert_eq!(changes.len(), 1);
    assert_eq!(changes[0].str_or("change", ""), "player_input");
}

#[test]
fn a_replay_names_what_it_does_not_repeat_and_refuses_broken_files() {
    let mut play = Play::new();
    play.walk(0, 10);
    play.edit_x(CRATE, 6.0);
    play.walk(10, 10);
    let recording = play.build_replay().unwrap();
    let changes = recording["unreplayable_changes"].elements();
    assert_eq!(changes.len(), 1);
    assert_eq!(changes[0].str_or("change", ""), "scene_edit");
    assert_eq!(changes[0]["tick"].as_u64(), Some(10));
    assert!(warnings(&mut play, &recording).contains("unreplayable_changes"));
    play.stop_replay();

    let parse = |text: &str| Json::parse(text.as_bytes()).unwrap();
    let edits_of_nothing = parse(
        r#"{"entities": [{"uuid": "00000000-0000-4000-8000-0000000000ff", "removed_components": ["Mesh"]}]}"#,
    );
    refused(play.start_replay(&Json::array(), None), "must be an object");
    let broken: [(&str, Option<Json>, &str); 8] = [
        ("start_scene_hash", None, "start_scene_hash"),
        ("schema_version", Some(Json::from(99)), "schema_version 99"),
        (
            "fixed_timestep_sec",
            Some(Json::from(0.01)),
            "same tick rate",
        ),
        ("start_tick", Some(Json::from(u64::MAX)), "start_tick"),
        ("ticks", Some(Json::array()), "no ticks"),
        ("ticks", Some(parse(r#"[{"count": 0}]"#)), "ticks[0].count"),
        ("start_scene_edits", None, "start_scene_edits"),
        (
            "start_scene_edits",
            Some(edits_of_nothing),
            "is not in the scene",
        ),
    ];
    for (key, value, problem) in broken {
        let file = with(&recording, |file| match value {
            Some(value) => file.set(key, value),
            None => file.remove(key),
        });
        refused(play.start_replay(&file, None), problem);
    }

    let foreign = with(&recording, |file| {
        file["tuning"].set("no_such_domain", Json::object());
        file.set("game_module", "other_game");
        let hashes = json_object! { "game://prefabs/no_such.prefab.json": "0000000000000000" };
        file.set("prefabs", hashes);
    });
    let warnings = warnings(&mut play, &foreign);
    for name in ["no_such_domain", "other_game", "no_such.prefab.json"] {
        assert!(warnings.contains(name), "{warnings}");
    }
}

#[test]
fn a_replay_warns_when_a_prefab_changed_since() {
    let mut play = Play::new();
    play.walk(0, 20);
    let recording = play.build_replay().unwrap();
    let spark = "game://prefabs/spark.prefab.json";
    assert!(recording["prefabs"].contains(spark));
    assert!(!warnings(&mut play, &recording).contains("spark"));
    play.stop_replay();

    let entity = json_object! {
        "uuid": crate::arena::uuid(6).to_string(), "name": "Changed", "components": Json::object(),
    };
    write(
        &play.disk.game(),
        "prefabs/spark.prefab.json",
        &file(5, vec![entity]),
    );
    play.world.prefabs.clear();
    let warnings = warnings(&mut play, &recording);
    assert!(
        warnings.contains("spark.prefab.json' changed"),
        "{warnings}"
    );
}

#[test]
fn a_replay_of_another_tick_rate_is_refused() {
    let mut recorder = Play::with(|config| config.tick_hz = 30);
    recorder.walk(0, 10);
    let recording = recorder.build_replay().unwrap();
    let mut play = Play::new();
    refused(
        play.start_replay(&recording, None),
        "recorded at 30 ticks a second, this game runs 60",
    );
}

#[test]
fn every_play_has_its_own_seed_unless_one_is_set() {
    let seed = |play: &Play| play.world.entities().seed();
    let mut chance = Play::with(|config| config.random_seed = None);
    let first = seed(&chance);
    chance.walk(0, 60);
    assert_eq!(seed(&chance), first);
    let recording = chance.build_replay().unwrap();
    chance.stop_play().unwrap();
    assert_ne!(seed(&chance), first);

    let mut fixed = Play::with(|config| config.random_seed = Some(7));
    fixed.walk(0, 5);
    fixed.stop_play().unwrap();
    assert_eq!(seed(&fixed), 7);
    fixed.start_replay(&recording, None).unwrap();
    assert_eq!(seed(&fixed), first);
    fixed.watch();
    assert_eq!(fixed.matches_recording(), Some(true));
    assert_eq!(fixed.scene_path(), Some(ARENA));
    assert!((fixed.recorded_play().length_sec - 60.0 * TICK_SEC).abs() < 1.0e-9);
}

#[test]
fn a_watched_replay_gives_the_tuning_back_when_it_is_left() {
    for watches_to_the_end in [true, false] {
        let mut play = Play::new();
        play.walk(0, 30);
        let recording = play.build_replay().unwrap();
        play.set_speed(33.0);
        play.start_replay(&recording, None).unwrap();
        play.frames(1);
        assert_eq!(play.speed(), 3.0);
        if watches_to_the_end {
            play.watch();
            assert_eq!(play.speed(), 3.0);
        }
        play.stop_replay();
        assert_eq!(play.speed(), 33.0);
    }
}

#[test]
fn a_replay_starts_without_a_screen_that_is_gone() {
    let mut play = Play::new();
    play.walk(0, 30);
    let recording = with(&play.build_replay().unwrap(), |file| {
        file.set("start_ui_screens", vec!["game://ui/gone.ui.json"]);
    });
    assert!(warnings(&mut play, &recording).contains("gone.ui.json"));
    play.watch();
    assert_eq!(play.matches_recording(), Some(true));
}

#[test]
fn a_tuning_saved_after_a_replay_has_the_values_that_people_set() {
    let mut play = Play::new();
    play.walk(0, 30);
    let recording = play.build_replay().unwrap();
    play.set_speed(33.0);
    play.start_replay(&recording, None).unwrap();
    play.watch();
    // Setup: the end of the recording shows with the tuning of its time.
    assert_eq!(play.speed(), 3.0);

    let slot = play.world.find_tuning("hero").unwrap();
    let unsaved = find_unsaved_tuning_fields(&play.world, slot);
    assert_eq!(unsaved["speed_mps"].as_f64(), Some(33.0));
    let path = play.save_tuning("hero").unwrap();
    let saved = play.files().read_json(&path).unwrap();
    assert_eq!(saved["values"]["speed_mps"].as_f64(), Some(33.0));
    assert_eq!(play.speed(), 3.0);
}
