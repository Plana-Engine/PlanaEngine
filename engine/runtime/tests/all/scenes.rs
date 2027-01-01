use plana_core::asset_path::ScenePath;
use plana_core::error::ErrorCode;
use plana_core::input::{InputFrame, KeyCode};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reflect::FieldFilter;
use plana_core::string_id::StringId;
use plana_gameplay::game_state::SceneLoadRequest;
use plana_input::actions::{InputBindingsParams, UI_INPUT_CONTEXT};
use plana_runtime::runtime::Runtime;
use plana_world::scene::SCHEMA_VERSION;

use crate::arena::{
    ARENA, ArenaGame, CAVE, CRATE, Disk, POST, Play, TICK_SEC, file, write, write_text,
};

fn near(a: f64, b: f64) -> bool {
    (a - b).abs() < 1.0e-9
}
fn game_loads(play: &mut Play, scene: Option<&str>) {
    let path = scene.map(ScenePath::from_text).unwrap_or_default();
    play.world.send_request(SceneLoadRequest {
        path: Some(path),
        ..SceneLoadRequest::default()
    });
    play.walk(0, 2);
}

#[test]
fn a_held_key_continues_through_a_door_but_starts_anew_in_a_new_session() {
    let mut play = Play::new();
    let mut held = InputFrame::default();
    held.keys.down.insert(KeyCode::Space);
    play.platform().inject_game_input(held.clone());
    play.frames(1);
    play.world.send_request(SceneLoadRequest {
        path: Some(ScenePath::from_text(CAVE)),
        ..SceneLoadRequest::default()
    });
    play.platform().inject_game_input(held.clone());
    play.frames(1);
    assert_eq!(play.scene_path(), Some(CAVE));
    let pressed = |play: &mut Play| {
        play.platform().inject_game_input(held.clone());
        play.platform()
            .take_game_input(&InputFrame::default())
            .was_key_pressed(KeyCode::Space)
    };
    assert!(!pressed(&mut play));
    play.load_scene(ARENA).unwrap();
    assert!(pressed(&mut play));
}

#[test]
fn a_scene_that_does_not_load_leaves_the_open_one() {
    let mut play = Play::new();
    play.walk(0, 3);
    write_text(&play, "game://scenes/broken.scene.json", "{");
    write_text(&play, "game://scenes/array.scene.json", "[]");
    let hash = play.simulation_state_hash();
    for (scene, code, problem) in [
        ("missing", ErrorCode::NotFound, "not found"),
        ("broken", ErrorCode::InvalidData, "is not valid JSON"),
        ("array", ErrorCode::InvalidData, "scene"),
    ] {
        let path = format!("game://scenes/{scene}.scene.json");
        let error = play.load_scene(&path).expect_err(scene);
        assert_eq!(error.code, code, "{error}");
        assert!(error.message.contains(problem), "{error}");
        assert_eq!(play.simulation_state_hash(), hash);
        assert_eq!(play.scene_path(), Some(ARENA));
    }
}

#[test]
fn the_report_says_when_a_scene_needs_another_game() {
    let mut play = Play::new();
    let own_game = play.game_name().unwrap().to_owned();
    for (needed, is_missing) in [
        (None, false),
        (Some(&*own_game), false),
        (Some("pond"), true),
    ] {
        let mut scene = file(i64::from(SCHEMA_VERSION), Vec::new());
        if let Some(game) = needed {
            scene.set("required_game_module", game);
        }
        let path = "game://scenes/needy.scene.json";
        write(&play.disk.game(), "scenes/needy.scene.json", &scene);
        play.load_scene(path).unwrap();
        assert_eq!(play.world.required_game_module.as_deref(), needed);
        let game = play.inspect_part("game").unwrap();
        assert_eq!(game["scene_required"].as_str(), needed);
        assert_eq!(game["scene_mismatch"].as_bool(), Some(is_missing));
    }
}

#[test]
fn an_engine_does_not_start_without_its_first_scene() {
    let disk = Disk::new();
    let mut config = disk.config();
    config.scene = Some("game://scenes/none.scene.json".to_owned());
    let refused = Runtime::new(config, Some(Box::new(ArenaGame)));
    let error = refused.err().expect("must be refused");
    assert!(error.message.contains("none.scene.json"), "{error}");
}

#[test]
fn a_tuning_file_with_a_mistake_is_named() {
    let disk = Disk::new();
    let file = json_object! {
        "schema_version": 1, "values": json_object! { "no_such": 1 },
    };
    write(&disk.game(), "tuning/hero.json", &file);
    let mut config = disk.config();
    config.hot_reload = false;
    let refused = Runtime::new(config.clone(), Some(Box::new(ArenaGame)));
    let error = refused.err().expect("must be refused");
    assert!(error.message.contains("game://tuning/hero.json"), "{error}");

    config.hot_reload = true;
    Runtime::new(config, Some(Box::new(ArenaGame))).unwrap();
}

#[test]
fn a_game_has_tuning_files_of_its_own() {
    let disk = Disk::new();
    let tuning = |values: Json| json_object! { "schema_version": 1, "values": values };
    let hero = tuning(json_object! { "speed_mps": 5.0 });
    write(&disk.game(), "tuning/hero.json", &hero);
    let render = tuning(json_object! { "max_decals": 7 });
    write(&disk.game(), "tuning/render.json", &render);
    let rotate = json_object! { "rotate": Json::from(vec![Json::from("KeyX")]) };
    let contexts = json_object! { "Default": json_object! { "actions": rotate } };
    let bindings = tuning(json_object! { "contexts": contexts });
    write(&disk.game(), "tuning/input_bindings.json", &bindings);

    let mut play = Play::on(disk, |_| {});
    assert_eq!(play.speed(), 5.0);
    let render = play.world.tuning_to_json("render", FieldFilter::Saved);
    assert_eq!(render["max_decals"].as_i64(), Some(7));
    // A context of the game replaces the engine's of the same name and leaves the others.
    let bindings = play.world.tuning::<InputBindingsParams>();
    let default = &bindings.contexts[&StringId::new("Default")];
    let has = |action| default.actions.contains_key(&StringId::new(action));
    assert!(has("rotate") && !has("jump"));
    assert!(bindings.contexts.contains_key(&UI_INPUT_CONTEXT));

    play.set_speed(7.0);
    let too_fast = json_object! { "speed_mps": 1000.0 };
    play.patch_tuning("hero", &too_fast).expect_err("too fast");
    assert_eq!(play.speed(), 7.0);
}

#[test]
fn stopping_puts_the_scene_back_with_the_edits_made_before_the_play() {
    let edited = || {
        let mut play = Play::new();
        play.set_paused(true);
        play.frames(2);
        assert_eq!(play.stop_play().unwrap(), None);
        play.edit_x(CRATE, 6.0);
        play.frames(2);
        play
    };
    let mut never_played = edited();
    never_played.frames(2);

    let mut play = edited();
    let edits = play.scene_edits().to_json();
    play.set_paused(false);
    play.walk(0, 90);
    assert_eq!(play.count_named("Hero"), 1);
    let stopped = play.stop_play().unwrap().unwrap();
    assert_eq!(stopped.scene.as_deref(), Some(ARENA));
    assert_eq!(stopped.unsaved_entities, 1);
    assert!(play.is_paused());
    assert_eq!(play.rewind_position().length_sec, 0.0);
    assert_eq!(play.tick(), 4);
    play.frames(2);
    assert_eq!(play.count_named("Hero"), 0);
    assert_eq!(play.scene_edits().to_json(), edits);
    assert_eq!(
        play.simulation_state_hash(),
        never_played.simulation_state_hash()
    );
}

#[test]
fn stopping_keeps_the_edits_made_while_playing() {
    let mut play = Play::new();
    play.set_paused(true);
    play.frames(2);
    play.edit_x(POST, 3.0);
    play.set_paused(false);
    play.walk(0, 30);
    play.rewind(5.0 * TICK_SEC);
    assert!(near(play.x_of(POST), 3.0));

    play.set_paused(false);
    play.walk(5, 5);
    play.edit_x(CRATE, 4.0);
    let (world, edits) = play.world_and_edits();
    let placed = world.spawn("Placed");
    edits.record_spawn(world, placed, None);
    play.walk(10, 30);
    let stopped = play.stop_play().unwrap().unwrap();
    assert_eq!(stopped.skipped_entities, []);
    assert!(near(play.x_of(POST), 3.0));
    assert!(near(play.x_of(CRATE), 4.0));
    assert_eq!(play.count_named("Placed"), 1);
    assert_eq!(play.count_named("Hero"), 0);
    assert_eq!(play.scene_edits().len(), 3);
}

#[test]
fn edits_outlive_the_scenes_the_game_loads() {
    type Visit = fn(&mut Play);
    let visits: [(&str, Visit); 4] = [
        ("the same scene", |play| {
            game_loads(play, None);
            assert_eq!(play.scene_path(), Some(ARENA));
            assert!(near(play.x_of(CRATE), 6.0));
        }),
        ("another scene", |play| {
            game_loads(play, Some(CAVE));
            assert_eq!(play.scene_path(), Some(CAVE));
            assert!(play.scene_edits().is_empty());
        }),
        ("another scene and back", |play| {
            game_loads(play, Some(CAVE));
            game_loads(play, Some(ARENA));
            assert!(near(play.x_of(CRATE), 6.0));
        }),
        ("another scene and a new build of the game", |play| {
            game_loads(play, Some(CAVE));
            let dropped = play.swap_game(Some(Box::new(ArenaGame)));
            assert_eq!(dropped.unwrap(), [""; 0]);
            assert_eq!(play.scene_path(), Some(CAVE));
        }),
    ];
    for (visited, visit) in visits {
        let mut play = Play::new();
        play.set_paused(true);
        play.frames(2);
        play.edit_x(CRATE, 6.0);
        let edits = play.scene_edits().to_json();
        play.set_paused(false);
        play.walk(0, 5);
        visit(&mut play);

        let stopped = play.stop_play().unwrap().unwrap();
        assert_eq!(stopped.discarded_entities, 0, "{visited}");
        assert_eq!(play.scene_path(), Some(ARENA), "{visited}");
        assert_eq!(play.tick(), 2, "{visited}");
        assert!(near(play.x_of(CRATE), 6.0), "{visited}");
        assert_eq!(play.scene_edits().to_json(), edits, "{visited}");
    }
}

#[test]
fn a_scene_whose_file_is_gone_restarts_as_it_was_last_read() {
    let mut play = Play::new();
    play.walk(0, 5);
    std::fs::remove_file(play.disk.game().join("scenes/arena.scene.json")).unwrap();
    game_loads(&mut play, None);
    assert_eq!(play.scene_path(), Some(ARENA));
    assert!(near(play.x_of(CRATE), 5.0));
    assert_eq!(play.score(), 0);
}

#[test]
fn a_request_that_nothing_registered_is_refused() {
    Play::new()
        .send_recorded_request("NoSuchRequest", &Json::object())
        .expect_err("must be refused");
}

#[test]
fn stopping_goes_back_to_a_scene_without_a_file_as_it_was() {
    let mut play = Play::new();
    play.open_empty_scene("sketch").unwrap();
    play.set_paused(false);
    play.walk(0, 5);
    game_loads(&mut play, Some(CAVE));
    assert_eq!(play.world.scene_name, "cave");
    play.stop_play().unwrap().unwrap();
    assert_eq!(play.scene_path(), None);
    assert_eq!(play.world.scene_name, "sketch");
}
