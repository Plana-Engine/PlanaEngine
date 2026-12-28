//! A prefab that is open by itself, on a stage of its own, and prefabs that change another one.

use plana_core::math::Vec3;
use plana_world::components::{Camera, ChildOf, DirectionalLight, GlobalTransform, Transform};
use serde_json::{Value, json};

use crate::yard::{
    BULB, LAMP, LAMP_ROOT, POST, YARD, Yard, at_height, child_of, count, lamp_prefab,
    lamp_prefab_with, text, uuid,
};

const TALL_LAMP: &str = "game://prefabs/tall_lamp.prefab.json";

fn load(yard: &mut Yard, path: &str) -> Value {
    yard.run("scene_load", json!({ "path": path }))
}
fn open_lamp() -> Yard {
    let mut yard = Yard::closed_with_prefabs();
    yard.open_with_hot_reload();
    load(&mut yard, LAMP);
    yard
}
fn is_open(yard: &Yard) -> bool {
    let root = yard.runtime().find_open_prefab_root();
    root.is_some() && root == yard.find(LAMP_ROOT)
}

#[test]
fn a_prefab_opens_by_itself_on_a_stage_that_a_save_leaves_out() {
    let mut yard = Yard::with_prefabs();
    let loaded = load(&mut yard, LAMP);
    assert_eq!(loaded["prefab_root_uuid"], LAMP_ROOT);
    assert!(is_open(&yard));
    let world = yard.world();
    assert!(!world.query::<&Camera>().is_empty());
    assert!(!world.query::<&DirectionalLight>().is_empty());
    let floor = yard.entity(&yard.uuid_of("PreviewFloor"));
    assert!(world.is_spawned_at_runtime(floor));
    let height = world.expect::<GlobalTransform>(floor).position.y;
    assert!((height - -0.5).abs() < 1e-6);

    yard.patch(BULB, at_height(1.5));
    let handle = json!({ "name": "Handle", "components": at_height(2.0) });
    let handle = yard.make("entity_spawn", handle);
    let parent = yard.world().expect::<ChildOf>(yard.entity(&handle)).parent;
    assert_eq!(parent.unwrap().id, uuid(LAMP_ROOT));

    yard.save();
    assert_eq!(count(&yard.read(LAMP)["entities"]), 3);
    let bulb = &yard.read_entity(LAMP, "Bulb")["components"]["Transform"];
    assert_eq!(bulb["position"][1], 1.5);
    assert!(yard.read_entity(LAMP, "Handle").is_object());
    assert!(!yard.has_edits());

    yard.undo();
    assert!(!yard.has(&handle));

    yard.run("sim_step", json!({ "frames": 5 }));
    yard.run("sim_stop", json!({}));
    assert!(yard.has_named("PreviewFloor"));
    assert!(is_open(&yard));

    yard.save();
    load(&mut yard, YARD);
    assert!(!yard.has_named("PreviewFloor"));
    assert!(yard.runtime().find_open_prefab_root().is_none());
}

#[test]
fn a_stop_keeps_the_unsaved_edits_of_an_open_prefab() {
    let mut yard = open_lamp();
    let handle = json!({ "name": "Handle", "components": at_height(2.0) });
    yard.run("entity_spawn", handle);
    yard.play_and_pause(5);
    yard.run("sim_stop", json!({}));
    assert!(yard.has_named("Handle"));
    assert!(yard.has_named("PreviewFloor"));
    assert!(is_open(&yard));
}

#[test]
fn a_prefab_saved_by_itself_reaches_the_instances_placed_later() {
    let mut yard = Yard::with_prefabs();
    load(&mut yard, LAMP);
    yard.patch(BULB, at_height(3.0));
    yard.save();
    load(&mut yard, YARD);
    let lamp = yard.make("prefab_spawn", json!({ "path": LAMP }));
    assert_eq!(yard.y_of(&yard.bulb_of(&lamp)), 3.0);
}

#[test]
fn an_edit_that_would_break_the_open_prefab_is_refused() {
    let mut yard = open_lamp();
    let floor = yard.uuid_of("PreviewFloor");
    let before = yard.capture();
    let holds_no_other = "cannot hold another prefab";
    for (name, params, told) in [
        ("prefab_spawn", json!({ "path": LAMP }), holds_no_other),
        (
            "prefab_create",
            json!({ "uuid": BULB, "path": "game://prefabs/bulb.prefab.json" }),
            holds_no_other,
        ),
        (
            "entity_despawn",
            json!({ "uuid": LAMP_ROOT }),
            "exactly one root",
        ),
        (
            "entity_duplicate",
            json!({ "uuid": LAMP_ROOT }),
            "exactly one root",
        ),
        (
            "entity_patch",
            json!({ "uuid": LAMP_ROOT, "components": at_height(1.0) }),
            "each placed instance has its own",
        ),
        (
            "entity_patch",
            json!({ "uuid": BULB, "remove_components": ["ChildOf"] }),
            LAMP_ROOT,
        ),
        (
            "entity_patch",
            json!({ "uuid": BULB, "components": child_of(&floor) }),
            "preview stage",
        ),
    ] {
        let refused = yard.refusal(name, params);
        assert!(refused.contains(told), "{name}: {refused}");
    }
    assert_eq!(yard.capture(), before);
}

#[test]
fn a_file_that_is_no_prefab_does_not_open_or_reload_as_one() {
    let mut yard = open_lamp();
    let mut two_roots = lamp_prefab();
    let components = two_roots.pointer_mut("/entities/1/components").unwrap();
    components.as_object_mut().unwrap().remove("ChildOf");
    yard.write(LAMP, &two_roots);
    assert_eq!(yard.reloaded_in_a_frame(), 0);
    let has_parent = |yard: &Yard| yard.world().has::<ChildOf>(yard.entity(BULB));
    assert!(has_parent(&yard));
    yard.refusal("scene_load", json!({ "path": LAMP }));
    assert!(has_parent(&yard));

    yard.write(LAMP, &lamp_prefab_with(Some(4.0)));
    assert_eq!(yard.reloaded_in_a_frame(), 1);
    assert_eq!(yard.y_of(BULB), 4.0);
    assert!(yard.has_named("PreviewFloor"));
}

// Variants.

fn start_with_tall_lamp() -> Yard {
    let mut yard = Yard::closed_with_prefabs();
    yard.open_with_hot_reload();
    let params = json!({ "base": LAMP, "path": TALL_LAMP });
    let created = yard.run("prefab_create_variant", params);
    assert_eq!(created["prefab"], TALL_LAMP);
    yard
}
fn open_tall_lamp() -> Yard {
    let mut yard = start_with_tall_lamp();
    let loaded = load(&mut yard, TALL_LAMP);
    assert_eq!(loaded["prefab_root_uuid"], LAMP_ROOT);
    let taller = json!({ "Transform": { "scale": [1.0, 2.0, 1.0] } });
    yard.patch(BULB, taller);
    yard
}
fn empty_variant() -> Value {
    json!({ "schema_version": 5, "base_prefab": LAMP, "entities": [] })
}
fn scale_of_bulb(yard: &Yard) -> Vec3 {
    yard.world().expect::<Transform>(yard.entity(BULB)).scale
}

#[test]
fn a_new_variant_only_names_its_base_and_undo_removes_it() {
    let mut yard = start_with_tall_lamp();
    assert_eq!(yard.read(TALL_LAMP), empty_variant());
    let missing = "game://prefabs/none.prefab.json";
    for (base, path, told) in [
        (LAMP, TALL_LAMP, "exists"),
        (missing, "game://prefabs/other.prefab.json", missing),
        (LAMP, "game://scenes/a.scene.json", "prefab"),
    ] {
        let params = json!({ "base": base, "path": path });
        let refused = yard.refusal("prefab_create_variant", params);
        assert!(refused.contains(told), "{refused}");
    }
    assert_eq!(count(&yard.undo()["problems"]), 0);
    assert!(!yard.file_of(TALL_LAMP).exists());
}

#[test]
fn a_prefab_file_that_cannot_be_written_leaves_the_history_as_it_was() {
    let mut yard = start_with_tall_lamp();
    yard.undo();
    let in_the_way = yard.file_of("game://prefabs/not_a_folder");
    std::fs::write(in_the_way, "a file").unwrap();
    let path = "game://prefabs/not_a_folder/other.prefab.json";
    yard.refusal(
        "prefab_create_variant",
        json!({ "base": LAMP, "path": path }),
    );
    let history = yard.run("edit_history", json!({}));
    assert_eq!(count(&history["steps"]), 0);
    yard.redo();
    assert_eq!(yard.read(TALL_LAMP), empty_variant());
}

#[test]
fn an_open_variant_saves_only_what_differs_from_its_base() {
    let mut yard = open_tall_lamp();
    yard.save();
    let saved = yard.read(TALL_LAMP);
    let differs = json!([
        { "name": "Bulb", "components": { "Transform": { "scale": [1.0, 2.0, 1.0] } } },
    ]);
    assert_eq!(saved["base_prefab"], LAMP);
    assert_eq!(saved["entities"], differs);
    assert_eq!(yard.read(LAMP), lamp_prefab());
    assert!(!yard.has_edits());
    assert_eq!(yard.reloaded_in_a_frame(), 0);
}

#[test]
fn a_changed_base_reaches_the_open_variant_and_keeps_its_unsaved_edit() {
    let mut yard = open_tall_lamp();
    for height in [4.0, 5.0] {
        yard.write(LAMP, &lamp_prefab_with(Some(height)));
        assert_eq!(yard.reloaded_in_a_frame(), 1);
        assert_eq!(yard.y_of(BULB), height);
        assert_eq!(scale_of_bulb(&yard).y, 2.0);
    }
}

#[test]
fn a_stop_brings_back_the_whole_variant_with_its_unsaved_edit() {
    let mut yard = open_tall_lamp();
    yard.play_and_pause(5);
    yard.run("sim_stop", json!({}));
    assert_eq!(yard.y_of(BULB), 1.0);
    assert_eq!(scale_of_bulb(&yard).y, 2.0);
}

#[test]
fn an_edit_of_a_placed_variant_is_saved_into_the_variant() {
    let mut yard = start_with_tall_lamp();
    let tall = yard.run("prefab_spawn", json!({ "path": TALL_LAMP }));
    let bulb = text(&tall["entity_uuids"][1]).to_owned();
    yard.patch(&bulb, at_height(3.0));
    yard.save();
    assert_eq!(yard.read(LAMP), lamp_prefab());
    let saved = yard.read(TALL_LAMP);
    assert_eq!(count(&saved["entities"]), 1);
    let height = &saved["entities"][0]["components"]["Transform"]["position"][1];
    assert_eq!(*height, 3.0);
}

#[test]
fn a_base_that_would_break_its_variant_is_not_saved() {
    let mut yard = open_tall_lamp();
    yard.save();
    load(&mut yard, LAMP);
    yard.run("entity_despawn", json!({ "uuid": BULB }));
    let refused = yard.refusal("scene_save", json!({}));
    assert!(refused.contains(TALL_LAMP), "{refused}");
    assert_eq!(yard.read(LAMP), lamp_prefab());
    assert!(!yard.has(POST));
}
