//! Undo and redo of the steps that wrote or changed a prefab file, and what they do to the scenes that use it.

use plana_core::asset_path::PrefabPath;
use plana_world::prefab::SpawnOptions;
use plana_world::prefab::authoring::is_instance_part;
use serde_json::json;

use crate::yard::{
    FIRST_LAMP, LAMP, POST, SECOND_LAMP, YARD, Yard, agent, child_of, count, lamp_prefab,
};

const POST_PREFAB: &str = "game://prefabs/post.prefab.json";

fn make_post_prefab(yard: &mut Yard) {
    let params = json!({ "uuid": POST, "path": POST_PREFAB });
    yard.run("prefab_create", params);
    assert!(yard.file_of(POST_PREFAB).exists());
}
#[track_caller]
fn assert_reopens(yard: &mut Yard) {
    yard.reopen();
    assert!(yard.has(POST));
}
/// It may refuse.
fn try_undo(yard: &mut Yard) {
    _ = yard.invoke("edit_undo", &json!({}), &plana_agent::EditSource::Person);
}

#[test]
fn undo_keeps_a_made_prefab_that_was_worked_on_since() {
    let mut yard = Yard::with_prefabs();
    make_post_prefab(&mut yard);
    let mut file = yard.read(POST_PREFAB);
    file["entities"][0]["components"]["PointLight"] = json!({});
    yard.write(POST_PREFAB, &file);
    let worked_on = yard.read_text(POST_PREFAB);
    try_undo(&mut yard);
    assert_eq!(yard.read_text(POST_PREFAB), worked_on);
}

#[test]
fn undo_keeps_a_made_prefab_that_a_saved_scene_points_to() {
    let mut yard = Yard::with_prefabs();
    make_post_prefab(&mut yard);
    yard.save();
    yard.undo();
    assert_reopens(&mut yard);
}

#[test]
fn undo_after_another_load_leaves_no_instance_without_its_file() {
    let load_again: [fn(&mut Yard); 2] = [
        |yard| {
            yard.play(3);
            yard.run("sim_stop", json!({}));
        },
        |yard| {
            yard.save();
            yard.run("scene_reload", json!({}));
        },
    ];
    for load_again in load_again {
        let mut yard = Yard::with_prefabs();
        make_post_prefab(&mut yard);
        load_again(&mut yard);
        try_undo(&mut yard);
        yard.save();
        assert_reopens(&mut yard);
    }
}

#[test]
fn undo_of_a_file_step_leaves_the_other_instances_linked_to_their_prefab() {
    let mut yard = Yard::closed_with_prefabs();
    yard.open_with_hot_reload();
    make_post_prefab(&mut yard);
    yard.undo();
    let bulb = yard.entity(&yard.bulb_of(FIRST_LAMP));
    assert!(is_instance_part(yard.world(), bulb));

    let mut moved = lamp_prefab();
    moved["entities"][1]["components"]["Transform"]["position"] = json!([5.0, 1.0, 0.0]);
    yard.write(LAMP, &moved);
    assert_eq!(yard.reloaded_in_a_frame(), 1);
    assert_eq!(yard.x_of(&yard.bulb_of(FIRST_LAMP)), 5.0);

    let copy = yard.make("entity_duplicate", json!({ "uuid": FIRST_LAMP }));
    yard.save();
    assert_reopens(&mut yard);
    assert_eq!(yard.count_bulbs(&copy), 1);
}

#[test]
fn a_made_prefab_with_parts_can_be_undone_saved_redone_and_saved() {
    let mut yard = Yard::with_prefabs();
    let flag = json!({ "name": "Flag", "components": child_of(POST) });
    yard.run("entity_spawn", flag);
    make_post_prefab(&mut yard);
    yard.undo();
    yard.save();
    yard.redo();
    yard.save();
    assert_reopens(&mut yard);
    assert_eq!(yard.children_named(POST, "Flag").len(), 1);
}

#[test]
fn undo_of_a_reply_that_saved_a_changed_part_takes_it_back_in_every_instance() {
    let mut yard = Yard::with_prefabs();
    yard.commands_mut().begin_undo_group(&agent(), Vec::new());
    let bulb = yard.bulb_of(FIRST_LAMP);
    yard.agent_moves(&bulb, 5.0);
    yard.agent_runs("scene_save", json!({}));
    yard.commands_mut().end_undo_group(&agent());
    assert_eq!(yard.x_of(&yard.bulb_of(SECOND_LAMP)), 5.0);

    assert_eq!(count(&yard.undo()["problems"]), 0);
    assert_eq!(yard.x_of(&yard.bulb_of(FIRST_LAMP)), 0.0);
    assert_eq!(yard.x_of(&yard.bulb_of(SECOND_LAMP)), 0.0);
}

#[test]
fn an_undone_delete_of_an_instance_deletes_nothing_in_its_prefab() {
    let mut yard = Yard::with_prefabs();
    yard.run("entity_despawn", json!({ "uuid": FIRST_LAMP }));
    yard.move_to(POST, 1.0);
    yard.run("scene_save", json!({ "uuids": [POST] }));
    yard.undo();
    yard.undo();
    assert_eq!(yard.count_bulbs(FIRST_LAMP), 1);

    let edits = yard.runtime().scene_edits();
    assert!(!edits.iter().any(|(_, edits)| edits.is_despawned()));
    yard.save();
    assert_eq!(yard.count_bulbs(FIRST_LAMP), 1);
    assert_eq!(yard.count_bulbs(SECOND_LAMP), 1);
    assert_eq!(count(&yard.read(LAMP)["entities"]), 2);
}

#[test]
fn an_instance_of_the_game_deleted_while_playing_deletes_nothing_in_its_prefab() {
    let spawn_lamp = |yard: &mut Yard| {
        yard.play(3);
        let world = &mut yard.runtime_mut().world;
        let path = PrefabPath::from_text(LAMP);
        let lamp = world
            .commands()
            .spawn_prefab(&path, SpawnOptions::default());
        world.apply_commands();
        lamp.id.to_string()
    };
    for is_undone in [true, false] {
        let mut yard = Yard::with_prefabs();
        let spawned = spawn_lamp(&mut yard);
        assert_eq!(yard.count_bulbs(&spawned), 1);
        yard.run("entity_despawn", json!({ "uuid": spawned }));
        if is_undone {
            yard.undo();
            assert!(yard.world().is_spawned_at_runtime(yard.entity(&spawned)));
        } else {
            // The next play spawns it again under the same uuid.
            yard.run("sim_stop", json!({}));
            assert_eq!(spawn_lamp(&mut yard), spawned);
        }
        yard.save();
        assert_eq!(yard.count_bulbs(&spawned), 1);
        assert_eq!(count(&yard.read(LAMP)["entities"]), 2);
        assert_eq!(count(&yard.read(YARD)["entities"]), 3);
    }
}

#[test]
fn undo_of_a_deleted_and_saved_part_treats_every_instance_the_same() {
    let go_on: [fn(&mut Yard); 3] = [
        |_| {},
        |yard| {
            yard.play(3);
            yard.run("sim_stop", json!({}));
            assert_eq!(yard.count_bulbs(FIRST_LAMP), 1);
        },
        // Deleted and put back once more, with a save in between.
        |yard| {
            yard.redo();
            yard.move_to(POST, 1.0);
            yard.save();
            yard.undo();
            yard.undo();
        },
    ];
    for go_on in go_on {
        let mut yard = Yard::with_prefabs();
        let bulb = yard.bulb_of(FIRST_LAMP);
        yard.run("entity_despawn", json!({ "uuid": bulb }));
        yard.save();
        assert_eq!(yard.count_bulbs(SECOND_LAMP), 0);
        yard.undo();
        assert_eq!(yard.count_bulbs(FIRST_LAMP), 1);
        go_on(&mut yard);
        yard.save();
        assert_eq!(yard.count_bulbs(FIRST_LAMP), 1);
        assert_eq!(yard.count_bulbs(SECOND_LAMP), 1);
        assert_eq!(count(&yard.read(LAMP)["entities"]), 2);
        assert_eq!(count(&yard.read(YARD)["entities"]), 3);
        assert_reopens(&mut yard);
        assert_eq!(yard.count_bulbs(FIRST_LAMP), 1);
    }
}
