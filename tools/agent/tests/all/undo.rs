//! The one undo history of the person and the agents.

use plana_agent::EditSource;
use plana_core::math::Quat;
use plana_gameplay::player::Player;
use plana_world::components::{ChildOf, GlobalTransform, PointLight, RUNTIME_WRITE};
use plana_world::entity::EntityId;
use serde_json::{Value, json};

use crate::yard::{
    FENCE, FIRST_LAMP as LAMP, POST, SIGN, Yard, agent, child_of, count, text, uuid,
};

fn change_spring_bone(patch: &Value) -> Value {
    json!({ "Domain": "spring_bone", "Patch": patch })
}

#[test]
fn edits_of_the_person_and_an_agent_undo_newest_first_and_redo_in_order() {
    let mut yard = Yard::plain();
    yard.move_to(POST, 1.0);
    let reply = yard.commands_mut().begin_undo_group(&agent(), Vec::new());
    yard.agent_moves(POST, 2.0);
    yard.agent_runs("entity_spawn", json!({ "Name": "Fence" }));
    yard.commands_mut().end_undo_group(&agent());
    yard.move_to(POST, 3.0);
    let steps = yard.commands().undo_stack().steps();
    assert_eq!(steps.len(), 3);
    assert_eq!(steps[1].group(), reply);
    assert_eq!(*steps[1].source(), agent());

    // An agent never takes back the person's edit.
    let refused = yard.agent_refusal("edit_undo", json!({}));
    assert!(refused.contains("not yours"), "{refused}");
    assert_eq!(yard.x_of(POST), 3.0);

    yard.undo();
    assert_eq!(yard.x_of(POST), 2.0);
    yard.undo();
    assert_eq!(yard.x_of(POST), 1.0);
    assert!(!yard.has_named("Fence"));
    assert!(!yard.commands().undo_stack().has_step_of(reply));
    yard.undo();
    assert_eq!(yard.x_of(POST), 0.0);
    assert!(!yard.has_edits());
    let refused = yard.refusal("edit_undo", json!({}));
    assert!(refused.contains("nothing to undo"), "{refused}");

    yard.redo();
    yard.redo();
    assert_eq!(yard.x_of(POST), 2.0);
    assert!(yard.has_named("Fence"));
    assert!(yard.commands().undo_stack().has_step_of(reply));

    // After a new edit the person's third move cannot be made again.
    yard.agent_moves(POST, 9.0);
    let refused = yard.refusal("edit_redo", json!({}));
    assert!(refused.contains("nothing to redo"), "{refused}");
    yard.agent_runs("edit_undo", json!({}));
    assert_eq!(yard.x_of(POST), 2.0);
}

#[test]
fn the_history_lists_who_changed_what_and_an_older_step_can_be_reverted() {
    let mut yard = Yard::plain();
    yard.move_to(POST, 1.0);
    yard.agent_moves(LAMP, 5.0);
    yard.move_to(POST, 2.0);

    let history = yard.run("edit_history", json!({}));
    assert_eq!(count(&history["Steps"]), 3);
    assert_eq!(history["Steps"][0]["By"], "person");
    let of_agent = &history["Steps"][1];
    assert_eq!(of_agent["Step"], 1);
    assert_eq!(of_agent["By"], "agent");
    assert_eq!(of_agent["Session"], "chat");
    let moved = json!([{
        "Target": "Lamp", "What": "Transform.Position",
        "Before": "[0.0,2.0,0.0]", "Now": "[5.0,0.0,0.0]",
    }]);
    assert_eq!(of_agent["Changes"], moved);

    // An agent reverts only its own steps, the person any. The newer moves of the Post stay.
    let refused = yard.agent_refusal("edit_revert", json!({ "Step": 0 }));
    assert!(refused.contains("not yours"), "{refused}");
    yard.run("edit_revert", json!({ "Step": 1 }));
    assert_eq!(yard.x_of(LAMP), 0.0);
    assert_eq!(yard.x_of(POST), 2.0);
    let steps = yard.commands().undo_stack().steps();
    assert_eq!(steps.len(), 4);
    assert_eq!(*steps[3].source(), EditSource::Person);

    // The revert is an edit of its own.
    yard.undo();
    assert_eq!(yard.x_of(LAMP), 5.0);
    let refused = yard.refusal("edit_revert", json!({ "Step": 7 }));
    assert!(refused.contains("no step 7"), "{refused}");
}

#[test]
fn reverting_an_older_step_keeps_the_newer_edits_unsaved() {
    let mut yard = Yard::plain();
    yard.move_to(LAMP, 5.0);
    yard.move_to(POST, 2.0);
    yard.run("edit_revert", json!({ "Step": 0 }));

    yard.save();
    yard.load_again();
    assert_eq!(yard.x_of(POST), 2.0);
    assert_eq!(yard.x_of(LAMP), 0.0);
}

#[test]
fn reverting_an_older_tuning_step_keeps_the_newer_values_of_other_fields() {
    let mut yard = Yard::plain();
    let before = yard.tuning("spring_bone")["ReferenceRateHz"].clone();
    for patch in [
        json!({ "ReferenceRateHz": 77.0 }),
        json!({ "MaxTailSpeedMps": 99.0 }),
    ] {
        yard.run("tuning_patch", change_spring_bone(&patch));
    }

    let history = yard.run("edit_history", json!({}));
    let listed = &history["Steps"][1]["Changes"][0];
    assert_eq!(listed["Target"], "tuning spring_bone");
    assert_eq!(listed["What"], "ReferenceRateHz");
    assert_eq!(listed["Before"], before.to_string());

    yard.run("edit_revert", json!({ "Step": 0 }));
    let now = yard.tuning("spring_bone");
    assert_eq!(now["ReferenceRateHz"], before);
    assert_eq!(now["MaxTailSpeedMps"], 99.0);
}

#[test]
fn an_edit_of_the_person_during_a_reply_stays_between_the_steps_of_the_reply() {
    let mut yard = Yard::plain();
    let reply = yard.commands_mut().begin_undo_group(&agent(), Vec::new());
    yard.agent_moves(POST, 1.0);
    yard.agent_moves(POST, 2.0);
    yard.move_to(LAMP, 5.0);
    yard.agent_moves(POST, 3.0);
    yard.commands_mut().end_undo_group(&agent());

    let steps = yard.commands().undo_stack().steps();
    assert_eq!(steps.len(), 3);
    assert_eq!(steps[0].group(), reply);
    assert_eq!(*steps[1].source(), EditSource::Person);
    assert_eq!(steps[2].group(), reply);
    yard.undo();
    assert_eq!(yard.x_of(POST), 2.0);
    assert_eq!(yard.x_of(LAMP), 5.0);
}

#[test]
fn undo_and_redo_answer_whose_edit_it_was_and_what_came_back() {
    let mut yard = Yard::plain();
    yard.agent_runs("entity_despawn", json!({ "Uuid": POST }));
    let undone = yard.undo();
    assert_eq!(undone["By"], "agent");
    assert_ne!(count(&undone["Changes"]), 0);
    assert_eq!(count(&undone["RevivedUuids"]), 2);
    let made_again = yard.redo();
    assert_eq!(count(&made_again["RevivedUuids"]), 0);
    assert_eq!(made_again["Changes"][0]["What"], "removed");

    yard.undo();
    yard.agent_moves(POST, 4.0);
    let refused = yard.refusal("edit_redo", json!({}));
    assert!(refused.contains("the AI made a new edit"), "{refused}");
}

#[test]
fn a_patch_that_changes_nothing_makes_no_step() {
    let mut yard = Yard::plain();
    yard.run("entity_patch", json!({ "Uuid": POST, "Name": " Post " }));
    assert!(yard.commands().undo_stack().steps().is_empty());
    assert!(!yard.has_edits());
    let refused = yard.refusal("entity_patch", json!({ "Uuid": POST, "Name": "  " }));
    assert!(refused.contains("blank"), "{refused}");
}

#[test]
fn an_entity_of_the_scene_does_not_go_under_one_that_the_game_made() {
    let mut yard = Yard::plain();
    let world = yard.world();
    let player = world.query::<(EntityId, &Player)>().into_iter().next();
    let (player, _) = player.expect("the yard has a player");
    assert!(world.is_spawned_at_runtime(player));
    let player = world.entities().uuid(player).unwrap().to_string();
    let attach = json!({ "Uuid": POST, "Components": child_of(&player) });
    let refused = yard.refusal("entity_patch", attach);
    assert!(refused.contains("the game made that parent"), "{refused}");
}

#[test]
fn undoing_every_kind_of_edit_and_redoing_it_gives_the_same_world_both_ways() {
    let mut yard = Yard::plain();
    let mut states = vec![yard.capture()];
    let edits = [
        (
            "entity_patch",
            json!({ "Uuid": POST, "Name": "Gate", "Components": { "Tag": { "Tag": "wood" } } }),
        ),
        (
            "entity_patch",
            json!({ "Uuid": LAMP, "RemoveComponents": ["PointLight"] }),
        ),
        (
            "entity_patch",
            json!({ "Uuid": LAMP, "Components": { "PointLight": { "RangeM": 4.0 } } }),
        ),
        (
            "entity_spawn",
            json!({ "Name": "Fence", "Components": { "Transform": { "Position": [1.0, 2.0, 3.0] } } }),
        ),
        (
            "tuning_patch",
            change_spring_bone(&json!({ "ReferenceRateHz": 77.0 })),
        ),
        // With its Lamp.
        ("entity_despawn", json!({ "Uuid": POST })),
    ];
    for (name, params) in edits {
        yard.run(name, params);
        states.push(yard.capture());
        assert_ne!(states[states.len() - 1], states[states.len() - 2]);
    }
    for _ in 0..2 {
        for (place, state) in states.iter().enumerate().rev().skip(1) {
            assert_eq!(count(&yard.undo()["Problems"]), 0);
            assert_eq!(yard.capture(), *state, "undo to {place}");
        }
        for (place, state) in states.iter().enumerate().skip(1) {
            assert_eq!(count(&yard.redo()["Problems"]), 0);
            assert_eq!(yard.capture(), *state, "redo to {place}");
        }
    }
}

#[test]
fn undo_names_each_kind_of_thing_it_put_back() {
    let mut yard = Yard::plain();
    yard.move_to(POST, 1.0);
    assert_eq!(yard.undo()["Summary"], "1 entities put back");
    yard.run("entity_spawn", json!({ "Name": "Fence" }));
    assert_eq!(yard.undo()["Summary"], "1 spawned entities removed");
    let tuning = change_spring_bone(&json!({ "ReferenceRateHz": 77.0 }));
    yard.run("tuning_patch", tuning.clone());
    let restored = "tuning 'spring_bone.ReferenceRateHz' restored";
    assert_eq!(yard.undo()["Summary"], restored);

    let person = EditSource::Person;
    yard.commands_mut().begin_undo_group(&person, Vec::new());
    yard.run("tuning_patch", tuning);
    let path = "game://prefabs/lamp.prefab.json";
    yard.run("prefab_create", json!({ "Uuid": LAMP, "Path": path }));
    yard.commands_mut().end_undo_group(&person);
    let all = format!("1 entities put back; {restored}; 1 prefab files restored");
    assert_eq!(yard.undo()["Summary"], all);
}

#[test]
fn only_a_step_of_the_drag_itself_is_raised_over_the_work_of_an_agent() {
    let mut yard = Yard::plain();
    let person = EditSource::Person;
    yard.commands_mut().begin_undo_group(&person, Vec::new());
    yard.agent_moves(LAMP, 1.0);
    assert!(!yard.commands_mut().raise_undo_group(&person));

    yard.move_to(POST, 1.0);
    yard.agent_moves(LAMP, 2.0);
    assert!(yard.commands_mut().raise_undo_group(&person));
    yard.undo();
    assert_eq!((yard.x_of(POST), yard.x_of(LAMP)), (0.0, 2.0));

    yard.move_to(POST, 1.0);
    yard.agent_moves(POST, 3.0);
    assert!(!yard.commands_mut().raise_undo_group(&person));
    assert_eq!(yard.x_of(POST), 3.0);
}

#[test]
fn an_agent_cannot_edit_what_the_person_drags() {
    let mut yard = Yard::plain();
    let person = EditSource::Person;
    let held = vec![LAMP.to_owned(), "spring_bone".to_owned()];
    yard.commands_mut().begin_undo_group(&person, held);
    yard.move_to(LAMP, 1.0);
    yard.move_to(LAMP, 2.0);

    let rename = json!({ "Uuid": LAMP, "Name": "Mine" });
    let path = "game://prefabs/a.prefab.json";
    for (name, params) in [
        ("entity_patch", rename.clone()),
        ("entity_despawn", json!({ "Uuid": POST })),
        ("prefab_create", json!({ "Uuid": POST, "Path": path })),
        (
            "tuning_patch",
            change_spring_bone(&json!({ "Enabled": false })),
        ),
    ] {
        let refused = yard.agent_refusal(name, params);
        assert!(refused.contains("dragging"), "{name}: {refused}");
    }
    let refused = yard.agent_refusal("edit_undo", json!({}));
    assert!(refused.contains("not yours"), "{refused}");
    // The drag; a refused command leaves no step.
    assert_eq!(yard.commands().undo_stack().steps().len(), 1);
    // Another entity is free.
    yard.agent_moves(POST, 4.0);

    yard.commands_mut().end_undo_group(&person);
    yard.agent_runs("entity_patch", rename);
}

#[test]
fn undoing_a_saved_edit_makes_an_unsaved_change() {
    let mut yard = Yard::plain();
    yard.move_to(POST, 1.0);
    yard.move_to(POST, 2.0);
    yard.run("entity_despawn", json!({ "Uuid": LAMP }));
    yard.save();
    assert!(!yard.has_edits());
    // Saving is not an edit.
    assert_eq!(yard.commands().undo_stack().steps().len(), 3);

    yard.undo();
    yard.undo();
    assert_eq!(yard.x_of(POST), 1.0);
    assert!(yard.has_edits());
    yard.save();
    yard.load_again();
    assert_eq!(yard.x_of(POST), 1.0);
    assert!(yard.has_named("Lamp"));
}

#[test]
fn a_failed_edit_leaves_no_step_and_another_scene_drops_those_of_the_old_one() {
    let mut yard = Yard::plain();
    yard.refusal("tuning_patch", change_spring_bone(&json!({ "NoSuch": 1 })));
    let unknown = json!({ "Uuid": POST, "Components": { "NoSuch": 1 } });
    yard.refusal("entity_patch", unknown);
    assert!(yard.commands().undo_stack().steps().is_empty());

    let before = yard.tuning("spring_bone");
    let patch = json!({ "ReferenceRateHz": 77.0 });
    yard.run("tuning_patch", change_spring_bone(&patch));
    yard.move_to(POST, 1.0);
    yard.move_to(POST, 2.0);
    yard.load_again();
    assert_eq!(count(&yard.undo()["Problems"]), 1);
    assert_eq!(yard.commands().undo_stack().steps().len(), 1);
    assert_eq!(count(&yard.undo()["Problems"]), 0);
    assert_eq!(yard.tuning("spring_bone"), before);
}

#[test]
fn a_copied_subtree_is_undone_whole() {
    let mut yard = Yard::plain();
    let before = yard.capture();
    let copy = yard.run("entity_duplicate", json!({ "Uuid": POST }));
    assert_eq!(count(&copy["EntityUuids"]), 2);
    let root = text(&copy["EntityUuids"][0]);
    let lamp = text(&copy["EntityUuids"][1]);
    assert_ne!(root, POST);
    let entity = yard.entity(lamp);
    let link = yard.world().expect::<ChildOf>(entity);
    assert_eq!(link.parent.unwrap().id.to_string(), root);
    assert!(yard.world().has::<PointLight>(entity));

    let after = yard.capture();
    yard.undo();
    assert_eq!(yard.capture(), before);
    yard.redo();
    assert_eq!(yard.capture(), after);

    yard.save();
    yard.load_again();
    assert!(yard.has(lamp));
}

#[test]
fn entities_copied_together_link_to_the_copies_of_each_other() {
    let mut yard = Yard::plain();
    let watcher = json!({ "Name": "Watcher", "Components": { "Transform": {} } });
    let watcher = yard.make("entity_spawn", watcher);
    let focus = json!({ "Camera": {}, "DepthOfField": { "FocusTarget": POST } });
    yard.patch(&watcher, focus);
    let before = yard.capture();
    let both = json!({ "Uuid": watcher, "WithUuids": [POST] });
    let copied = yard.run("entity_duplicate", both);
    assert_eq!(count(&copied["RootUuids"]), 2);
    assert_eq!(count(&copied["EntityUuids"]), 3);
    let target = &copied["Components"]["DepthOfField"]["FocusTarget"]["Uuid"];
    assert_eq!(*target, copied["RootUuids"][1]);
    yard.undo();
    assert_eq!(yard.capture(), before);

    let parent_and_child = json!({ "Uuid": POST, "WithUuids": [LAMP] });
    let refused = yard.refusal("entity_duplicate", parent_and_child);
    assert!(refused.contains("under another"), "{refused}");
}

#[test]
fn an_entity_can_keep_its_place_in_the_world_under_another_parent() {
    let mut yard = Yard::plain();
    let turned =
        json!({ "Position": [5.0, 0.0, 0.0], "Rotation": [0.0, 90.0, 0.0], "Scale": [2, 2, 2] });
    yard.patch(POST, json!({ "Transform": turned }));
    let place = |yard: &Yard| {
        let place = yard.world().expect::<GlobalTransform>(yard.entity(LAMP));
        (place.position, place.rotation, place.scale)
    };
    let start = place(&yard);
    let assert_in_place = |yard: &Yard| {
        let now = place(yard);
        assert!(now.0.offset_from(start.0).length() < 1e-4);
        assert!(Quat::dot(now.1, start.1).abs() > 0.9999);
        assert!((now.2 - start.2).length() < 1e-4);
    };
    let detach =
        json!({ "Uuid": LAMP, "RemoveComponents": ["ChildOf"], "KeepWorldTransform": true });
    yard.run("entity_patch", detach);
    assert!(!yard.world().has::<ChildOf>(yard.entity(LAMP)));
    assert_in_place(&yard);
    let attach = json!({ "Uuid": LAMP, "Components": child_of(POST), "KeepWorldTransform": true });
    yard.run("entity_patch", attach);
    assert!(yard.world().has::<ChildOf>(yard.entity(LAMP)));
    assert_in_place(&yard);
}

#[test]
fn an_edit_cannot_mark_an_entity_as_made_by_the_game() {
    let mut yard = Yard::plain();
    let mark = json!({ "Uuid": POST, "Components": { "RuntimeSpawned": {} } });
    let refused = yard.refusal("entity_patch", mark);
    assert!(refused.contains("RuntimeSpawned"), "{refused}");
    yard.move_to(POST, 2.0);
    assert!(yard.has_edits());
}

#[test]
fn undoing_the_removal_of_an_entity_of_the_game_leaves_nothing_for_the_scene_file() {
    let mut yard = Yard::plain();
    let world = &mut yard.runtime_mut().world;
    world
        .spawn_at_runtime(&RUNTIME_WRITE, "Spark", uuid(FENCE))
        .unwrap();
    let before = yard.capture();

    yard.run("entity_despawn", json!({ "Uuid": FENCE }));
    assert!(!yard.has(FENCE));
    assert!(!yard.has_edits());

    yard.undo();
    assert!(yard.world().is_spawned_at_runtime(yard.entity(FENCE)));
    assert_eq!(yard.capture(), before);
}

#[test]
fn reverting_a_replaced_parent_also_forgets_its_new_child() {
    let mut yard = Yard::plain();
    yard.commands_mut().begin_undo_group(&agent(), Vec::new());
    yard.agent_runs("entity_despawn", json!({ "Uuid": POST }));
    let post = json!({ "Uuid": POST, "Name": "Post", "Components": { "Transform": {} } });
    yard.agent_runs("entity_spawn", post);
    let spark = json!({
        "Uuid": FENCE, "Name": "Spark",
        "Components": { "Transform": {}, "ChildOf": { "Parent": POST } },
    });
    yard.agent_runs("entity_spawn", spark);
    yard.commands_mut().end_undo_group(&agent());

    yard.agent_runs("edit_revert", json!({ "Step": 0 }));
    yard.save();
    yard.load_again();
    assert!(yard.has_named("Lamp"));
    assert!(!yard.has_named("Spark"));
}

#[test]
fn undoing_the_spawn_of_a_saved_entity_that_the_game_removed_takes_it_out_of_the_file() {
    let mut yard = Yard::plain();
    yard.run("entity_spawn", json!({ "Name": "Key" }));
    yard.save();
    let world = &mut yard.runtime_mut().world;
    let key = world.find_by_name("Key").unwrap();
    world.despawn(key);

    yard.undo();
    yard.save();
    yard.load_again();
    assert!(yard.has_named("Post"));
    assert!(!yard.has_named("Key"));
}

#[test]
fn undoing_a_reply_that_moved_an_entity_under_a_new_parent_keeps_that_entity() {
    let mut yard = Yard::plain();
    let before = yard.capture();
    yard.commands_mut().begin_undo_group(&agent(), Vec::new());
    yard.agent_moves(LAMP, 5.0);
    yard.agent_runs("entity_spawn", json!({ "Uuid": FENCE, "Name": "Fence" }));
    let under_fence = json!({ "Uuid": LAMP, "Components": child_of(FENCE) });
    yard.agent_runs("entity_patch", under_fence);
    yard.commands_mut().end_undo_group(&agent());

    assert_eq!(count(&yard.undo()["Problems"]), 0);
    assert_eq!(yard.capture(), before);
    assert!(!yard.has_edits());
}

#[test]
fn reverting_an_older_spawn_tells_of_the_newer_children_that_go_with_it() {
    let mut yard = Yard::plain();
    yard.run("entity_spawn", json!({ "Uuid": FENCE, "Name": "Fence" }));
    let sign = json!({ "Uuid": SIGN, "Name": "Sign", "Components": child_of(FENCE) });
    yard.run("entity_spawn", sign);
    let reverted = yard.run("edit_revert", json!({ "Step": 0 }));
    assert_ne!(count(&reverted["Problems"]), 0);
    assert!(!yard.has(SIGN));

    // A sign without its fence would make the saved scene unreadable.
    yard.save();
    yard.load_again();
    assert!(!yard.has(SIGN));
    assert!(yard.has(LAMP));
}

#[test]
fn reverting_an_older_field_brings_no_component_back_that_was_removed_later() {
    let mut yard = Yard::plain();
    let dim = json!({ "PointLight": { "IntensityLm": 5.0 } });
    yard.run("entity_patch", json!({ "Uuid": LAMP, "Components": dim }));
    let remove = json!({ "Uuid": LAMP, "RemoveComponents": ["PointLight"] });
    yard.run("entity_patch", remove);
    let reverted = yard.run("edit_revert", json!({ "Step": 0 }));
    assert_eq!(count(&reverted["Problems"]), 1, "{reverted}");
    let lamp = yard.run("world_query", json!({ "Uuid": LAMP }));
    assert!(lamp["Entities"][0]["Components"]["PointLight"].is_null());
}

#[test]
fn taking_an_entity_off_its_parent_moves_it_in_the_same_edit() {
    let mut yard = Yard::plain();
    yard.move_to(POST, 5.0);
    let global_x = |yard: &Yard| {
        let place = yard.world().expect::<GlobalTransform>(yard.entity(LAMP));
        place.position.x
    };
    assert_eq!(global_x(&yard), 5.0);
    let detach = json!({ "Uuid": LAMP, "RemoveComponents": ["ChildOf"] });
    yard.run("entity_patch", detach);
    assert_eq!(global_x(&yard), 0.0);
    yard.undo();
    assert_eq!(global_x(&yard), 5.0);
}
