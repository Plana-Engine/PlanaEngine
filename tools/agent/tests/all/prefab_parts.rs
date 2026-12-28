//! Edits inside a placed prefab, which a save writes into the prefab for every instance.

use plana_world::components::Mesh;
use serde_json::{Value, json};

use crate::yard::{
    FIRST_LAMP, LAMP, POST, SECOND_LAMP, YARD, Yard, at_height, child_of, count, lamp_prefab_with,
    text,
};

fn saved_bulb(yard: &Yard) -> Value {
    yard.read_entity(LAMP, "Bulb")["components"].clone()
}

#[test]
fn the_prefab_takes_the_edits_and_every_instance_follows() {
    let mut yard = Yard::with_prefabs();
    let bulb = yard.bulb_of(FIRST_LAMP);
    yard.patch(&bulb, at_height(2.0));
    let other = yard.bulb_of(SECOND_LAMP);
    assert_eq!(yard.y_of(&other), 1.0);

    let look = json!({ "Camera": {}, "DepthOfField": { "focus_target": bulb } });
    yard.patch(FIRST_LAMP, look);
    yard.move_to(FIRST_LAMP, 1.0);
    let saved = yard.run("scene_save", json!({}));
    assert_eq!(count(&saved["prefabs"]), 1);
    assert_eq!(saved["prefabs"][0]["path"], LAMP);
    assert_eq!(saved["prefabs"][0]["live_instances"], 2);

    assert_eq!(saved_bulb(&yard)["Transform"]["position"][1], 2.0);
    let root = yard.read_entity(LAMP, "Lamp")["components"].clone();
    // An entity of the file by name.
    assert_eq!(root["DepthOfField"]["focus_target"], "Bulb");
    assert_eq!(root["Transform"], json!({}));
    assert_eq!(yard.y_of(&other), 2.0);
    for lamp in yard.read(YARD)["entities"].as_array().unwrap() {
        assert!(lamp["components"].get("DepthOfField").is_none());
        if lamp["uuid"] == FIRST_LAMP {
            let position = &lamp["components"]["Transform"]["position"];
            assert_eq!(*position, json!([1.0, 0.0, 0.0]));
        }
    }
}

#[test]
fn a_deleted_part_goes_from_the_prefab_and_every_instance() {
    let mut yard = Yard::with_prefabs();
    let bulb = yard.bulb_of(FIRST_LAMP);
    yard.run("entity_despawn", json!({ "uuid": bulb }));
    yard.save();
    assert_eq!(count(&yard.read(LAMP)["entities"]), 1);
    assert_eq!(yard.count_bulbs(SECOND_LAMP), 0);
}

#[test]
fn a_prefab_file_that_cannot_take_the_edits_refuses_the_save() {
    let mut yard = Yard::with_prefabs();
    yard.move_to(POST, 1.0);
    let bulb = yard.bulb_of(FIRST_LAMP);
    yard.patch(&bulb, at_height(2.0));
    let scene = yard.read_text(YARD);
    let break_file: [fn(&Yard); 3] = [
        |yard| yard.write(LAMP, &lamp_prefab_with(None)),
        |yard| std::fs::write(yard.file_of(LAMP), "{").unwrap(),
        |yard| std::fs::remove_file(yard.file_of(LAMP)).unwrap(),
    ];
    for break_file in break_file {
        break_file(&yard);
        let refused = yard.refusal("scene_save", json!({}));
        assert!(refused.contains("lamp.prefab.json"), "{refused}");
        assert_eq!(yard.read_text(YARD), scene);
    }
}

#[test]
fn an_edit_that_a_prefab_file_cannot_hold_is_refused_at_once() {
    let mut yard = Yard::with_prefabs();
    let bulb = yard.bulb_of(FIRST_LAMP);
    let focus = |target| json!({ "Camera": {}, "DepthOfField": { "focus_target": target } });
    for change in [
        json!({ "remove_components": ["ChildOf"] }),
        json!({ "components": child_of(POST) }),
        json!({ "components": child_of(SECOND_LAMP) }),
        json!({ "components": focus(POST) }),
    ] {
        let mut params = change;
        params["uuid"] = json!(bulb);
        let refused = yard.refusal("entity_patch", params);
        assert!(refused.contains("lamp.prefab.json"), "{refused}");
    }
    assert!(!yard.has_edits());

    yard.patch(FIRST_LAMP, focus(&bulb));
    let refused = yard.refusal("entity_despawn", json!({ "uuid": bulb }));
    assert!(refused.contains("DepthOfField.focus_target"), "{refused}");
    assert!(yard.has(&bulb));
    yard.save();
    assert!(!yard.has_edits());
    yard.run("entity_despawn", json!({ "uuid": FIRST_LAMP }));
    assert!(!yard.has(&bulb));
}

#[test]
fn the_last_edit_of_a_value_wins_whichever_instance_it_was_made_on() {
    for (earlier, later) in [(FIRST_LAMP, SECOND_LAMP), (SECOND_LAMP, FIRST_LAMP)] {
        let mut yard = Yard::with_prefabs();
        let (earlier, later) = (yard.bulb_of(earlier), yard.bulb_of(later));
        yard.patch(&earlier, at_height(2.0));
        yard.patch(&later, at_height(3.0));
        let sphere = json!({ "Mesh": { "mesh_asset_path": "engine://primitives/sphere" } });
        yard.patch(&earlier, sphere);

        let saved = yard.run("scene_save", json!({}));
        assert_eq!(count(&saved["prefabs"]), 1);
        assert_eq!(saved["prefabs"][0]["overruled_values"], 1);
        assert_eq!(yard.y_of(&earlier), 3.0);
        assert_eq!(yard.y_of(&later), 3.0);
        assert!(yard.world().has::<Mesh>(yard.entity(&later)));
        assert!(!yard.has_edits());
    }
}

#[test]
fn a_part_deleted_on_one_instance_and_changed_on_another_can_be_saved() {
    let mut yard = Yard::with_prefabs();
    let (changed, deleted) = (yard.bulb_of(FIRST_LAMP), yard.bulb_of(SECOND_LAMP));
    yard.patch(&changed, at_height(2.0));
    yard.run("entity_despawn", json!({ "uuid": deleted }));
    yard.save();
    assert_eq!(yard.count_bulbs(FIRST_LAMP), 0);
    assert!(!yard.has_edits());
}

#[test]
fn the_edit_of_one_instance_is_saved_or_discarded_without_the_others() {
    let start = || {
        let mut yard = Yard::with_prefabs();
        let (first, second) = (yard.bulb_of(FIRST_LAMP), yard.bulb_of(SECOND_LAMP));
        yard.patch(&first, at_height(2.0));
        yard.patch(&second, at_height(3.0));
        (yard, first, second)
    };
    let (mut yard, first, second) = start();
    let listed = yard.run("scene_changes", json!({}));
    assert_eq!(count(&listed["entities"]), 2);
    assert_eq!(listed["entities"][0]["prefab"], LAMP);
    yard.run("scene_save", json!({ "uuids": [first] }));
    assert_eq!(yard.y_of(&first), 2.0);
    assert_eq!(yard.y_of(&second), 3.0);
    assert_eq!(yard.runtime().scene_edits().len(), 1);
    // Discarded, the second takes what the first saved into their prefab.
    yard.run("scene_discard", json!({ "uuids": [second] }));
    assert_eq!(yard.y_of(&second), 2.0);

    let (mut yard, first, second) = start();
    yard.run("scene_discard", json!({ "uuids": [first] }));
    assert_eq!(yard.y_of(&first), 1.0);
    assert_eq!(yard.y_of(&second), 3.0);
    assert_eq!(yard.runtime().scene_edits().len(), 1);
}

/// The yard with an unsaved Post and an unsaved lamp, and the uuids of the lamp and its bulb.
fn start_with_new_lamp() -> (Yard, String, String) {
    let mut yard = Yard::with_prefabs();
    let lamp = yard.make("prefab_spawn", json!({ "path": LAMP }));
    let bulb = yard.bulb_of(&lamp);
    yard.move_to(POST, 7.0);
    (yard, lamp, bulb)
}

#[test]
fn a_part_of_an_instance_that_no_file_has_yet_can_be_discarded() {
    let (mut yard, lamp, bulb) = start_with_new_lamp();
    yard.patch(&bulb, at_height(5.0));
    yard.run("scene_discard", json!({ "uuids": [bulb] }));
    assert_eq!(yard.y_of(&bulb), 1.0);
    assert!(yard.has(&lamp));
    yard.undo();
    assert_eq!(yard.y_of(&bulb), 5.0);

    let (mut yard, lamp, bulb) = start_with_new_lamp();
    yard.run("entity_despawn", json!({ "uuid": bulb }));
    yard.run("scene_discard", json!({ "uuids": [bulb] }));
    assert_eq!(yard.count_bulbs(&lamp), 1);
}

#[test]
fn an_instance_that_no_file_has_yet_is_discarded_with_its_parts() {
    let (mut yard, lamp, bulb) = start_with_new_lamp();
    yard.patch(&bulb, at_height(5.0));
    yard.run("scene_discard", json!({ "uuids": [bulb, lamp, POST] }));
    assert!(!yard.has(&lamp));
    assert!(!yard.has(&bulb));
    assert_eq!(yard.x_of(POST), 0.0);
    assert!(!yard.has_edits());

    let (mut yard, lamp, bulb) = start_with_new_lamp();
    yard.run("entity_despawn", json!({ "uuid": bulb }));
    yard.run("scene_discard", json!({ "uuids": [lamp, POST] }));
    assert!(!yard.has(&bulb));
    assert!(!yard.has_edits());
}

#[test]
fn unsaved_edits_of_parts_are_there_after_a_stop() {
    let (mut yard, _, bulb) = start_with_new_lamp();
    yard.patch(&bulb, at_height(5.0));
    let deleted = yard.bulb_of(FIRST_LAMP);
    yard.run("entity_despawn", json!({ "uuid": deleted }));
    yard.play_and_pause(3);
    let stopped = yard.run("sim_stop", json!({}));
    assert_eq!(stopped["stopped"], true);
    assert_eq!(count(&stopped["skipped_edit_entities"]), 0);
    assert_eq!(yard.y_of(&bulb), 5.0);
    assert!(!yard.has(&deleted));
}

#[test]
fn an_unsaved_edit_of_a_part_stays_when_its_prefab_file_changes() {
    let mut yard = Yard::closed_with_prefabs();
    yard.open_with_hot_reload();
    let edited = yard.bulb_of(FIRST_LAMP);
    yard.patch(&edited, at_height(5.0));
    yard.write(LAMP, &lamp_prefab_with(Some(9.0)));
    assert_eq!(yard.reloaded_in_a_frame(), 1);
    assert_eq!(yard.y_of(&edited), 5.0);
    assert_eq!(yard.y_of(&yard.bulb_of(SECOND_LAMP)), 9.0);
}

#[test]
fn an_entity_of_the_scene_under_a_removed_part_stays_in_place() {
    let start = || {
        let mut yard = Yard::closed_with_prefabs();
        yard.open_with_hot_reload();
        let mut components = at_height(0.5);
        components["ChildOf"] = json!({ "parent": yard.bulb_of(SECOND_LAMP) });
        let moth = json!({ "name": "Moth", "components": components });
        let moth = yard.make("entity_spawn", moth);
        (yard, moth)
    };
    let remove_part: [fn(&mut Yard); 3] = [
        |yard| {
            yard.save();
            yard.write(LAMP, &lamp_prefab_with(None));
            assert_eq!(yard.reloaded_in_a_frame(), 1);
            assert_eq!(yard.runtime().scene_edits().len(), 1);
        },
        |yard| {
            yard.write(LAMP, &lamp_prefab_with(None));
            assert_eq!(yard.reloaded_in_a_frame(), 1);
        },
        // In the other instance.
        |yard| {
            let bulb = yard.bulb_of(FIRST_LAMP);
            yard.run("entity_despawn", json!({ "uuid": bulb }));
        },
    ];
    for remove_part in remove_part {
        let (mut yard, moth) = start();
        remove_part(&mut yard);
        yard.save();
        assert!(!yard.has_edits());
        assert_eq!(yard.count_bulbs(SECOND_LAMP), 0);
        yard.reopen();
        assert_eq!(yard.y_of(&moth), 1.5);
        assert_eq!(yard.children_named(SECOND_LAMP, "Moth"), [moth]);
    }
}

#[test]
fn a_changed_part_is_listed_by_its_name() {
    let mut yard = Yard::with_prefabs();
    let bulb = yard.bulb_of(FIRST_LAMP);
    yard.patch(&bulb, at_height(2.0));
    let listed = yard.run("scene_changes", json!({}));
    assert_eq!(text(&listed["entities"][0]["name"]), "Bulb");
}
