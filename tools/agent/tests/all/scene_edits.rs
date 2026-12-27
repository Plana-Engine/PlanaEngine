//! What is unsaved in the open scene: listing it, saving a part of it and putting it back.

use serde_json::{Value, json};

use crate::yard::{FENCE, FIRST_LAMP as LAMP, POST, YARD, Yard, child_of, count};

fn position(yard: &Yard, name: &str) -> Value {
    yard.read_entity(YARD, name)["Components"]["Transform"]["Position"].clone()
}

#[test]
fn the_list_of_changes_says_who_made_each() {
    let mut yard = Yard::plain();
    assert_eq!(count(&yard.run("scene_changes", json!({}))["Entities"]), 0);
    yard.move_to(POST, 1.0);
    yard.agent_runs("entity_patch", json!({ "Uuid": POST, "Name": "Pole" }));
    yard.run("entity_despawn", json!({ "Uuid": LAMP }));
    yard.agent_runs("entity_spawn", json!({ "Name": "Fence" }));

    let listed = yard.agent_runs("scene_changes", json!({}));
    assert_eq!(listed["ScenePath"], YARD);
    let entities = listed["Entities"].as_array().unwrap();
    assert_eq!(entities.len(), 3);
    let find = |name| {
        entities
            .iter()
            .find(|entity| entity["Name"] == name)
            .unwrap()
    };
    let pole = find("Pole");
    assert_eq!(pole["State"], "changed");
    let changes = json!([
        { "What": "Name", "By": "agent" },
        {
            "What": "Transform.Position", "By": "person",
            "InFile": "[0.0,0.0,0.0]", "Now": "[1.0,0.0,0.0]",
        },
    ]);
    assert_eq!(pole["Changes"], changes);
    assert_eq!(find("Lamp")["State"], "deleted");
    assert_eq!(find("Lamp")["Changes"][0]["By"], "person");
    assert_eq!(find("Fence")["State"], "new");
    assert_eq!(find("Fence")["Changes"][0]["By"], "agent");
}

#[test]
fn saving_picked_entities_leaves_the_other_changes_unsaved() {
    let mut yard = Yard::plain();
    yard.move_to(POST, 1.0);
    yard.move_to(LAMP, 2.0);
    yard.run("scene_save", json!({ "Uuids": [POST] }));
    assert_eq!(position(&yard, "Post"), json!([1.0, 0.0, 0.0]));
    assert_eq!(position(&yard, "Lamp"), json!([0.0, 2.0, 0.0]));
    let left = yard.run("scene_changes", json!({}));
    assert_eq!(count(&left["Entities"]), 1);
    assert_eq!(left["Entities"][0]["Uuid"], LAMP);
    assert_eq!(yard.x_of(LAMP), 2.0);

    // Undoing the saved change makes it an unsaved one again and leaves the lamp's alone.
    yard.undo();
    yard.undo();
    assert_eq!(yard.x_of(POST), 0.0);
    yard.save();
    // A field at its default is left out of the file.
    assert_eq!(position(&yard, "Post"), Value::Null);
}

#[test]
fn saving_a_new_entity_takes_the_new_entity_it_is_under() {
    let mut yard = Yard::plain();
    let fence = yard.make("entity_spawn", json!({ "Name": "Fence" }));
    let hinge = json!({ "Name": "Hinge", "Components": child_of(&fence) });
    let hinge = yard.make("entity_spawn", hinge);
    yard.run("entity_spawn", json!({ "Name": "Gate" }));
    let done = yard.run("scene_save", json!({ "Uuids": [hinge] }));
    assert_eq!(done["EditedEntities"], 2);
    for (name, is_saved) in [("Fence", true), ("Hinge", true), ("Gate", false)] {
        assert_eq!(yard.read_entity(YARD, name).is_object(), is_saved, "{name}");
    }
}

#[test]
fn saving_a_deleted_entity_takes_what_was_deleted_under_it() {
    let mut yard = Yard::plain();
    yard.run("entity_despawn", json!({ "Uuid": POST }));
    yard.run("scene_save", json!({ "Uuids": [POST] }));
    assert_eq!(count(&yard.read(YARD)["Entities"]), 0);
    assert!(!yard.has_edits());
}

#[test]
fn a_picked_entity_needs_a_change_and_goes_into_the_open_scene_only() {
    let mut yard = Yard::plain();
    let refused = yard.refusal("scene_save", json!({ "Uuids": [POST] }));
    assert!(refused.contains("scene_changes"), "{refused}");
    yard.move_to(POST, 1.0);
    let refused = yard.refusal("scene_save", json!({ "Uuids": [POST], "Path": YARD }));
    assert!(refused.contains("leave out"), "{refused}");
}

/// Discarding the picked entity after the edits gives the yard of the file, and undo the edited one.
#[track_caller]
fn check_discard(picked: &str, edit: impl FnOnce(&mut Yard)) {
    let mut yard = Yard::plain();
    let as_in_file = yard.capture();
    edit(&mut yard);
    let edited = yard.capture();
    yard.run("scene_discard", json!({ "Uuids": [picked] }));
    assert_eq!(yard.capture(), as_in_file);
    assert!(!yard.has_edits());
    yard.undo();
    assert_eq!(yard.capture(), edited);
}

#[test]
fn discarding_puts_entities_back_as_the_file_has_them() {
    check_discard(LAMP, |yard| {
        yard.agent_moves(LAMP, 4.0);
        let changed = json!({
            "Uuid": LAMP, "Name": "Lantern", "Components": { "Tag": { "Tag": "light" } },
            "RemoveComponents": ["PointLight"],
        });
        yard.agent_runs("entity_patch", changed);
    });
}

#[test]
fn a_discarded_deletion_brings_parent_and_child_back_together() {
    for picked in [POST, LAMP] {
        check_discard(picked, |yard| {
            yard.run("entity_despawn", json!({ "Uuid": POST }));
        });
    }
}

#[test]
fn an_entity_under_a_discarded_new_one_goes_back_to_its_own_parent() {
    check_discard(FENCE, |yard| {
        yard.run("entity_spawn", json!({ "Name": "Fence", "Uuid": FENCE }));
        yard.patch(LAMP, child_of(FENCE));
    });
}

#[test]
fn discarding_one_entity_keeps_the_changes_of_the_others() {
    let mut yard = Yard::plain();
    yard.move_to(POST, 1.0);
    yard.move_to(LAMP, 2.0);
    yard.run("scene_discard", json!({ "Uuids": [POST] }));
    assert_eq!(yard.x_of(POST), 0.0);
    assert_eq!(yard.x_of(LAMP), 2.0);
    assert_eq!(yard.runtime().scene_edits().len(), 1);
}
