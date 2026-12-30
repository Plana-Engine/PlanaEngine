//! Edits made while the game plays. Play, Stop and a rewind load the scene again; what the person changed and can undo
//! goes on.

use plana_agent::EditSource;
use plana_core::math::WorldPosition;
use plana_gameplay::player::Player;
use plana_runtime::runtime::FrameEnd;
use plana_world::components::{GlobalTransform, Transform};
use plana_world::world_systems::choose_active_camera;
use serde_json::{Value, json};

use crate::yard::{
    FIRST_LAMP, LAMP, POST, SECOND_LAMP, YARD, Yard, agent, count, lamp_prefab, yard_of_prefabs,
};

const OTHER: &str = "game://scenes/other.scene.json";
const BALL: &str = "018f3a10-0000-4000-8000-0000000000f1";

#[test]
fn stop_keeps_the_undo_steps_of_edits_before_and_during_play() {
    let mut yard = Yard::with_prefabs();
    yard.move_to(POST, 7.0);
    yard.play_and_pause(3);
    let bulb = yard.bulb_of(FIRST_LAMP);
    yard.move_to(&bulb, 5.0);
    yard.run("entity_despawn", json!({ "uuid": SECOND_LAMP }));
    yard.stop();

    yard.undo_cleanly();
    assert_eq!(yard.count_bulbs(SECOND_LAMP), 1);
    yard.undo_cleanly();
    assert_eq!(yard.x_of(&bulb), 0.0);
    assert_eq!(yard.x_of(POST), 7.0);
    yard.undo_cleanly();
    assert_eq!(yard.x_of(POST), 0.0);
    assert!(!yard.has_edits());

    for _ in 0..3 {
        yard.redo_cleanly();
    }
    assert_eq!(yard.x_of(POST), 7.0);
    assert_eq!(yard.x_of(&bulb), 5.0);
    assert!(!yard.has(SECOND_LAMP));
}

#[test]
fn undo_after_stop_jumps_instead_of_gliding_to_the_place_before() {
    let mut yard = Yard::with_prefabs();
    yard.move_to(POST, 7.0);
    yard.play(2);
    yard.stop();
    yard.undo_cleanly();
    let post = yard.entity(POST);
    let local = yard.world().expect::<Transform>(post).teleport_serial;
    let place = yard.world().expect::<GlobalTransform>(post);
    assert_eq!(place.position.x, 0.0);
    assert_eq!(place.teleport_serial, local);
    assert_ne!(local, 0);
}

#[test]
fn undo_after_stop_puts_back_the_value_of_the_scene_and_not_that_of_the_game() {
    let mut yard = Yard::with_prefabs();
    yard.play(2);
    yard.game_moves(POST, 3.0);
    yard.move_to(POST, 9.0);
    yard.stop();
    assert_eq!(yard.x_of(POST), 9.0);
    yard.undo();
    assert_eq!(yard.x_of(POST), 0.0);
    assert!(!yard.has_edits());
}

#[test]
fn undo_during_play_puts_back_the_value_of_the_game_and_leaves_the_scene_as_it_was() {
    let mut yard = Yard::with_prefabs();
    yard.play_and_pause(3);
    yard.game_moves(POST, 4.0);
    yard.move_to(POST, 9.0);
    yard.undo_cleanly();
    assert_eq!(yard.x_of(POST), 4.0);
    assert!(!yard.has_edits());
    yard.stop();
    assert_eq!(yard.x_of(POST), 0.0);
}

#[test]
fn an_edit_of_the_scene_that_stop_returns_to_waits_for_stop_to_be_undone() {
    let mut yard = Yard::with_prefabs();
    let mut other = yard_of_prefabs();
    other["scene_name"] = json!("other");
    yard.write(OTHER, &other);
    yard.move_to(POST, 7.0);
    yard.play(1);
    yard.game_opens(OTHER);

    assert_ne!(count(&yard.undo()["problems"]), 0);
    yard.stop();
    assert_eq!(yard.x_of(POST), 7.0);
    yard.undo_cleanly();
    assert_eq!(yard.x_of(POST), 0.0);
}

#[test]
fn a_scene_saved_under_another_name_goes_on_in_the_new_file() {
    let mut yard = Yard::with_prefabs();
    yard.move_to(POST, 7.0);
    let post = yard.entity(POST);
    yard.run("scene_save", json!({ "path": OTHER }));
    yard.runtime_mut().continue_scene_in(OTHER, &[]);
    assert_eq!(yard.runtime().scene_path(), Some(OTHER));
    assert!(!yard.has_edits());
    assert_eq!(yard.entity(POST), post);

    yard.undo_cleanly();
    yard.save();
    yard.runtime_mut().load_scene(OTHER).unwrap();
    assert_eq!(yard.x_of(POST), 0.0);
}

#[test]
fn a_rewind_keeps_the_edits_made_since_the_play_began() {
    // From the start of the scene, and from a keyframe.
    for (frames, target_sec) in [(30, 0.4), (300, 4.8)] {
        let mut yard = Yard::with_prefabs();
        yard.move_to(POST, 1.0);
        yard.play_and_pause(frames);
        let bulb = yard.bulb_of(FIRST_LAMP);
        let fence = yard.make("entity_spawn", json!({ "name": "Fence" }));
        yard.move_to(POST, 7.0);
        yard.move_to(&bulb, 5.0);
        yard.run("entity_despawn", json!({ "uuid": SECOND_LAMP }));

        yard.rewind_to(target_sec);
        assert_eq!(yard.x_of(POST), 7.0);
        assert_eq!(yard.x_of(&bulb), 5.0);
        assert!(yard.has(&fence));
        assert!(!yard.has(SECOND_LAMP));

        for _ in 0..4 {
            yard.undo_cleanly();
        }
        assert_eq!(yard.x_of(POST), 1.0);
        assert!(yard.has(SECOND_LAMP));
        assert!(!yard.has(&fence));
        yard.stop();
        assert_eq!(yard.x_of(POST), 1.0);
    }
}

#[test]
fn a_rewind_that_still_replays_cannot_be_paused_halfway() {
    let mut yard = Yard::with_prefabs();
    yard.play_and_pause(1300);
    let target = yard.runtime().rewind_position().length_sec * 0.95;
    yard.move_to(POST, 1.0);
    yard.runtime_mut().rewind_to(target).unwrap();
    assert!(yard.runtime().rewind_position().seeking);
    yard.refusal("sim_set_paused", json!({ "paused": true }));
    yard.refusal("sim_step", json!({ "frames": 1 }));
    for _ in 0..200 {
        if yard.runtime().rewind_position().seeking {
            let end = yard.runtime_mut().step_frame().unwrap();
            assert_eq!(end, FrameEnd::Continue);
        }
    }
    assert!(yard.runtime().is_paused());
    let position = yard.runtime().rewind_position();
    assert!((position.current_sec - target).abs() < 0.02);
}

#[test]
fn a_drag_stays_one_step_while_an_agent_edits_something_else() {
    let mut yard = Yard::with_prefabs();
    let commands = yard.commands_mut();
    commands.begin_undo_group(&EditSource::Person, Vec::new());
    yard.move_to(POST, 1.0);
    yard.agent_moves(FIRST_LAMP, 20.0);
    yard.move_to(POST, 2.0);
    yard.commands_mut().end_undo_group(&EditSource::Person);
    assert_eq!(yard.commands().undo_stack().steps().len(), 2);

    yard.undo();
    assert_eq!(yard.x_of(POST), 0.0);
    assert_eq!(yard.x_of(FIRST_LAMP), 20.0);
    assert_eq!(yard.runtime().scene_edits().len(), 1);
    yard.undo();
    assert_eq!(yard.x_of(FIRST_LAMP), 2.0);
    assert!(!yard.has_edits());
}

#[test]
fn the_person_cannot_undo_half_of_a_reply_that_is_still_going_on() {
    let mut yard = Yard::with_prefabs();
    yard.commands_mut().begin_undo_group(&agent(), Vec::new());
    yard.agent_moves(POST, 1.0);
    yard.refusal("edit_undo", json!({}));
    assert_eq!(yard.x_of(POST), 1.0);
    yard.commands_mut().end_undo_group(&agent());
    yard.undo();
    assert_eq!(yard.x_of(POST), 0.0);
}

#[test]
fn who_made_a_change_is_known_after_stop() {
    let mut yard = Yard::with_prefabs();
    yard.agent_moves(POST, 3.0);
    yard.play_and_pause(3);
    yard.stop();
    let listed = yard.run("scene_changes", json!({}));
    let change = &listed["entities"][0]["changes"][0];
    assert_eq!(change["by"], "agent");
    assert_eq!(change["in_file"], "[0.0,0.0,0.0]");
    assert_eq!(change["now"], "[3.0,0.0,0.0]");
}

#[test]
fn a_value_set_back_to_that_of_the_file_is_no_unsaved_change() {
    let there_and_back: [fn(&mut Yard); 3] = [
        |yard| {
            yard.move_to(POST, 1.0);
            assert!(yard.has_edits());
            yard.move_to(POST, 0.0);
        },
        |yard| {
            yard.run("entity_patch", json!({ "uuid": POST, "name": "Pole" }));
            assert!(yard.has_edits());
            yard.run("entity_patch", json!({ "uuid": POST, "name": "Post" }));
        },
        |yard| {
            yard.move_to(POST, 1.0);
            yard.save();
            yard.undo_cleanly();
            assert!(yard.has_edits());
            yard.redo_cleanly();
        },
    ];
    for there_and_back in there_and_back {
        let mut yard = Yard::with_prefabs();
        there_and_back(&mut yard);
        assert!(!yard.has_edits());
    }
}

// Files that change outside.

fn start_watching() -> Yard {
    let mut yard = Yard::closed_with_prefabs();
    yard.open_with_hot_reload();
    yard
}

#[test]
fn unsaved_edits_stay_on_the_screen_when_a_file_changes_outside() {
    let change_file: [fn(&mut Yard); 2] = [
        |yard| {
            let mut scene = yard_of_prefabs();
            scene["entities"][0]["components"]["Transform"]["position"] = json!([5.0, 0.0, 0.0]);
            scene["entities"][1]["components"]["Transform"]["position"] = json!([8.0, 0.0, 0.0]);
            yard.write(YARD, &scene);
            assert_eq!(yard.reloaded_in_a_frame(), 1);
            assert_eq!(yard.x_of(FIRST_LAMP), 8.0);
        },
        |yard| {
            let mut lamp = lamp_prefab();
            lamp["entities"][1]["components"]["Transform"]["position"] = json!([3.0, 1.0, 0.0]);
            yard.write(LAMP, &lamp);
            assert_eq!(yard.reloaded_in_a_frame(), 1);
        },
    ];
    for change_file in change_file {
        let mut yard = start_watching();
        let bulb = yard.bulb_of(FIRST_LAMP);
        yard.move_to(POST, 1.0);
        yard.move_to(&bulb, 5.0);
        yard.run("entity_despawn", json!({ "uuid": SECOND_LAMP }));
        change_file(&mut yard);
        assert_eq!(yard.x_of(POST), 1.0);
        assert_eq!(yard.x_of(&bulb), 5.0);
        assert!(!yard.has(SECOND_LAMP));
    }
}

#[test]
fn an_edit_of_an_entity_that_the_file_lost_outside_stays_unsaved() {
    let mut yard = start_watching();
    yard.move_to(POST, 1.0);
    let mut scene = yard_of_prefabs();
    scene["entities"].as_array_mut().unwrap().remove(0);
    yard.write(YARD, &scene);
    // For a few frames a file that is gone may only be being replaced.
    let reloaded: Vec<_> = (0..4).map(|_| yard.reloaded_in_a_frame()).collect();
    assert_eq!(reloaded.iter().sum::<u64>(), 1);
    assert!(!yard.has(POST));
    let saved = yard.run("scene_save", json!({}));
    assert_eq!(saved["skipped_uuids"], json!([POST]));
    assert!(yard.has_edits());
    yard.run("scene_discard", json!({ "uuids": [POST] }));
    assert!(!yard.has_edits());
}

#[test]
fn an_entity_whose_entry_went_away_and_came_back_outside_can_be_saved() {
    let mut yard = start_watching();
    yard.run("entity_despawn", json!({ "uuid": POST }));
    let mut scene = yard_of_prefabs();
    scene["scene_name"] = json!("yard, changed outside");
    yard.write(YARD, &scene);
    assert_eq!(yard.reloaded_in_a_frame(), 1);
    yard.save();
    assert!(!yard.has(POST));
    yard.undo();
    yard.move_to(POST, 2.0);
    yard.save();
    yard.reopen();
    assert_eq!(yard.x_of(POST), 2.0);
}

#[test]
fn save_as_writes_the_whole_scene_when_its_own_file_can_no_longer_be_read() {
    let break_file: [fn(&Yard); 2] = [
        |yard| std::fs::remove_file(yard.file_of(YARD)).unwrap(),
        |yard| std::fs::write(yard.file_of(YARD), "<<<<<<< HEAD").unwrap(),
    ];
    for break_file in break_file {
        let mut yard = Yard::with_prefabs();
        yard.move_to(POST, 7.0);
        break_file(&yard);
        yard.run("scene_save", json!({ "path": OTHER }));
        yard.runtime_mut().load_scene(OTHER).unwrap();
        assert_eq!(yard.x_of(POST), 7.0);
        assert_eq!(yard.count_bulbs(FIRST_LAMP), 1);
    }
}

// Single cases.

#[test]
fn a_falling_body_moved_along_one_axis_keeps_its_height_in_the_scene() {
    let height = |y| json!({ "Transform": { "position": [0.0, y, 7.0] } });
    for unsaved_height in [None, Some(60.0)] {
        let mut scene = yard_of_prefabs();
        let mut components = height(50.0);
        components["Collider"] = json!({});
        components["RigidBody"] = json!({ "motion_kind": "Dynamic" });
        let ball = json!({ "uuid": BALL, "name": "Ball", "components": components });
        scene["entities"].as_array_mut().unwrap().push(ball);
        let mut yard = Yard::closed_with_prefabs();
        yard.write(YARD, &scene);
        yard.open_paused();
        if let Some(unsaved) = unsaved_height {
            yard.patch(BALL, height(unsaved));
        }
        let scene_height = unsaved_height.unwrap_or(50.0);
        yard.play(30);
        let falling = yard.y_of(BALL);
        assert!(falling < scene_height);
        let only_x = json!({ "Transform": { "position": [5.0, null, null] } });
        yard.patch(BALL, only_x);
        let place = |yard: &Yard| yard.world().expect::<Transform>(yard.entity(BALL)).position;
        assert_eq!(place(&yard), WorldPosition::new(5.0, falling, 7.0));
        yard.stop();
        assert_eq!(place(&yard), WorldPosition::new(5.0, scene_height, 7.0));
    }
}

#[test]
fn null_keeps_a_number_only_where_there_is_one() {
    let mut yard = Yard::with_prefabs();
    for components in [
        json!({ "Transform": { "position": [5.0, null, null, 1.0] } }),
        json!({ "Camera": { "order": null } }),
    ] {
        let params = json!({ "uuid": POST, "components": components });
        yard.refusal("entity_patch", params);
    }
}

#[test]
fn no_prefab_is_made_of_what_a_running_game_changed() {
    let mut yard = Yard::with_prefabs();
    let params = json!({ "uuid": POST, "path": "game://prefabs/post.prefab.json" });
    yard.play_and_pause(3);
    let refused = yard.refusal("prefab_create", params.clone());
    assert!(refused.contains("sim_stop"), "{refused}");
    yard.stop();
    yard.run("prefab_create", params);
}

#[test]
fn a_new_empty_scene_has_its_player_in_the_first_play() {
    let mut yard = Yard::with_prefabs();
    yard.run("scene_new", json!({}));
    yard.play(1);
    assert_eq!(yard.world().query::<&Player>().iter().count(), 1);
}

#[test]
fn two_equal_cameras_choose_the_same_one_in_every_play() {
    let mut yard = Yard::with_prefabs();
    let later = "018f3a10-0000-4000-8000-0000000000f9";
    let earlier = "018f3a10-0000-4000-8000-0000000000f8";
    for uuid in [later, earlier] {
        let components = json!({ "Transform": {}, "Camera": {} });
        let params = json!({ "uuid": uuid, "name": "Camera", "components": components });
        yard.run("entity_spawn", params);
    }
    let active = |yard: &Yard| choose_active_camera(yard.world()).entity;
    assert_eq!(active(&yard), yard.find(earlier));
    yard.play_and_pause(3);
    yard.stop();
    assert_eq!(active(&yard), yard.find(earlier));
}

// What an edit leaves behind always opens again: Stop, a save and the next start of the Editor.

/// It may refuse.
fn try_patch(yard: &mut Yard, uuid: &str, components: Value) {
    let params = json!({ "uuid": uuid, "components": components });
    _ = yard.invoke("entity_patch", &params, &EditSource::Person);
}
/// A save may refuse, but what is on disk after it has to open.
#[track_caller]
fn assert_opens_after_save(yard: &mut Yard) {
    _ = yard.invoke("scene_save", &json!({}), &EditSource::Person);
    yard.reopen();
    assert!(yard.has(POST));
}

#[test]
fn no_value_of_a_prefab_component_makes_the_scene_unreadable() {
    let missing = "game://prefabs/missing.prefab.json";
    for (uuid, path, plays) in [
        (POST, "", false),
        (FIRST_LAMP, "", false),
        (FIRST_LAMP, missing, false),
        (FIRST_LAMP, missing, true),
    ] {
        let mut yard = Yard::with_prefabs();
        try_patch(&mut yard, uuid, json!({ "Prefab": { "path": path } }));
        if plays {
            yard.play(1);
            yard.stop();
        }
        assert_opens_after_save(&mut yard);
    }
}

#[test]
fn a_prefab_that_a_placed_child_could_not_hold_leaves_the_scene_readable() {
    let mut yard = Yard::with_prefabs();
    yard.patch(SECOND_LAMP, crate::yard::child_of(POST));
    yard.save();
    yard.reopen();
    // A RigidBody works only on an entity without a parent; the first lamp has none, the second one has.
    let body = json!({ "Collider": {}, "RigidBody": {} });
    try_patch(&mut yard, FIRST_LAMP, body);
    assert_opens_after_save(&mut yard);
    assert!(yard.has(SECOND_LAMP));
}

#[test]
fn an_instance_without_its_prefab_component_keeps_its_model_and_parts() {
    let go_on: [fn(&mut Yard); 2] = [assert_opens_after_save, |yard| {
        yard.play(1);
        yard.stop();
    }];
    for go_on in go_on {
        let mut yard = Yard::with_prefabs();
        let params = json!({ "uuid": FIRST_LAMP, "remove_components": ["Prefab"] });
        _ = yard.invoke("entity_patch", &params, &EditSource::Person);
        go_on(&mut yard);
        let lamp = yard.entity(FIRST_LAMP);
        assert!(yard.world().has::<plana_world::components::Mesh>(lamp));
        assert_eq!(yard.count_bulbs(FIRST_LAMP), 1);
    }
}

#[test]
fn a_copy_of_an_instance_that_the_game_spawned_survives_stop_and_a_save() {
    use plana_core::asset_path::PrefabPath;
    use plana_world::prefab::SpawnOptions;
    let mut yard = Yard::with_prefabs();
    yard.play(1);
    let options = SpawnOptions::default().with_name("Spawned");
    let commands = yard.runtime_mut().world.commands();
    commands.spawn_prefab(&PrefabPath::from_text(LAMP), options);
    yard.step(2);
    let spawned = yard.uuid_of("Spawned");
    assert!(yard.world().is_spawned_at_runtime(yard.entity(&spawned)));
    yard.runtime_mut().set_paused(true);
    let copy = yard.make("entity_duplicate", json!({ "uuid": spawned }));
    yard.stop();
    assert_eq!(yard.count_bulbs(&copy), 1);
    assert_opens_after_save(&mut yard);
    assert_eq!(yard.count_bulbs(&copy), 1);
}

#[test]
fn a_new_instance_with_a_changed_root_survives_stop_and_a_save() {
    for (command, params) in [
        ("prefab_spawn", json!({ "path": LAMP, "name": "Placed" })),
        ("entity_duplicate", json!({ "uuid": FIRST_LAMP })),
    ] {
        let mut yard = Yard::with_prefabs();
        let placed = yard.make(command, params);
        yard.patch(&placed, json!({ "Mesh": { "cast_shadows": false } }));
        yard.play(1);
        yard.stop();
        let casts_shadows = |yard: &Yard| {
            let placed = yard.entity(&placed);
            let mesh = yard.world().expect::<plana_world::components::Mesh>(placed);
            mesh.cast_shadows
        };
        assert!(!casts_shadows(&yard));
        assert_opens_after_save(&mut yard);
        assert!(yard.has(&placed));
    }
}

#[test]
fn one_unreadable_prefab_does_not_keep_the_rest_of_the_scene_from_opening() {
    let break_file: [fn(&Yard); 2] = [
        |yard| std::fs::write(yard.file_of(LAMP), "{").unwrap(),
        |yard| std::fs::remove_file(yard.file_of(LAMP)).unwrap(),
    ];
    for break_file in break_file {
        let mut yard = Yard::closed_with_prefabs();
        break_file(&yard);
        yard.open();
        assert!(yard.has(POST));
        yard.runtime_mut().load_scene(YARD).unwrap();
        assert!(yard.has(POST));
    }
}

#[test]
fn a_new_scene_without_a_file_outlives_a_fast_restart() {
    let mut yard = Yard::with_prefabs();
    yard.run("scene_new", json!({}));
    yard.run("entity_spawn", json!({ "name": "Fence" }));
    let file = yard.folder.path().join("fast_restart.json");
    let file = file.to_str().unwrap().to_owned();
    yard.runtime_mut().write_fast_restart(&file).unwrap();
    yard.reopen();
    yard.runtime_mut().load_fast_restart(&file).unwrap();
    assert!(yard.has_named("Fence"));
    assert_eq!(yard.runtime().scene_path(), None);
}
