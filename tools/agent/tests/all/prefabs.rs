//! Placing, making and unpacking prefabs.

use plana_core::uuid::Uuid;
use plana_world::components::{ChildOf, DepthOfField, Mesh, Name};
use plana_world::prefab::Prefab;
use plana_world::prefab::authoring::is_instance_part;
use serde_json::{Value, json};

use crate::yard::{
    BULB, FENCE, FIRST_LAMP, LAMP, POST, Yard, at, child_of, count, text, to_value, uuid,
};

const NEW: &str = "game://prefabs/new.prefab.json";

fn spawn_lamp(yard: &mut Yard) -> Value {
    yard.run("prefab_spawn", json!({ "Path": LAMP }))
}

#[test]
fn a_spawn_places_a_whole_instance() {
    let mut yard = Yard::with_prefabs();
    let alive = yard.world().entities().count();
    let params = json!({
        "Path": LAMP, "Name": "PorchLamp", "Position": [4.0, 0.0, -2.0], "LookAt": [4.0, 0.0, 10.0],
    });
    let spawned = yard.run("prefab_spawn", params);
    assert_eq!(spawned["Prefab"], LAMP);
    assert_eq!(count(&spawned["EntityUuids"]), 2);
    assert_eq!(yard.world().entities().count(), alive + 2);

    let root_uuid = text(&spawned["EntityUuids"][0]);
    let root = yard.entity(root_uuid);
    assert_eq!(yard.world().name_of(root), "PorchLamp");
    let marker = yard.world().expect::<Prefab>(root);
    assert_eq!(marker.path.as_str(), LAMP);
    assert_eq!(yard.x_of(root_uuid), 4.0);
    let bulb = yard.entity(text(&spawned["EntityUuids"][1]));
    assert_eq!(yard.world().parent_of(bulb), Some(root));
    // The prefab file brings the rest.
    assert_eq!(yard.runtime().scene_edits().len(), 1);

    let on_top = json!({ "Path": LAMP, "Parent": root_uuid, "Position": [0.0, 2.0, 0.0] });
    let on_top = yard.make("prefab_spawn", on_top);
    assert_eq!(yard.world().parent_of(yard.entity(&on_top)), Some(root));
}

#[test]
fn a_spawn_that_cannot_be_made_whole_changes_nothing() {
    let mut yard = Yard::with_prefabs();
    let before = yard.capture();
    let missing = "game://prefabs/missing.prefab.json";
    for (params, told) in [
        (
            json!({ "Path": LAMP, "Uuid": FIRST_LAMP }),
            "already used by entity 'Lamp'",
        ),
        (json!({ "Path": missing }), missing),
        (
            json!({ "Path": "game://scenes/lamp.prefab.json" }),
            "has no file",
        ),
        (json!({ "Path": LAMP, "Uuid": "nope" }), "Uuid"),
        (json!({ "Path": LAMP, "Position": [1.0, 2.0] }), "Position"),
        (json!({}), "Path"),
        (json!({ "Path": LAMP, "Parent": "nope" }), "nope"),
        (
            json!({ "Path": LAMP, "Parent": POST, "LookAt": [0.0, 0.0, 1.0] }),
            "LookAt",
        ),
    ] {
        let refused = yard.refusal("prefab_spawn", params);
        assert!(refused.contains(told), "{refused}");
        assert_eq!(yard.capture(), before);
    }
}

#[test]
fn a_copied_instance_has_its_own_parts_and_one_part_alone_is_not_copied() {
    let mut yard = Yard::with_prefabs();
    let spawned = spawn_lamp(&mut yard);
    let (root, bulb) = (&spawned["EntityUuids"][0], &spawned["EntityUuids"][1]);
    yard.refusal("entity_duplicate", json!({ "Uuid": bulb }));

    let edited = yard.runtime().scene_edits().len();
    let copy = yard.run("entity_duplicate", json!({ "Uuid": root }));
    assert_eq!(count(&copy["EntityUuids"]), 2);
    let copied_root = yard.entity(text(&copy["EntityUuids"][0]));
    let members = yard.world().prefab_instance_members(copied_root);
    assert_eq!(members, [uuid(text(&copy["EntityUuids"][1]))]);
    assert_eq!(yard.runtime().scene_edits().len(), edited + 1);
}

// Making one from what stands in the scene: the Post with a Flag under it, which a Watcher looks at.

struct Tower {
    yard: Yard,
    flag: String,
    watcher: String,
}

impl Tower {
    fn new() -> Self {
        let mut yard = Yard::with_prefabs();
        yard.move_to(POST, 5.0);
        let flag = json!({ "Name": "Flag", "Components": child_of(POST) });
        let flag = yard.make("entity_spawn", flag);
        let focus =
            json!({ "Transform": {}, "Camera": {}, "DepthOfField": { "FocusTarget": flag } });
        let watcher = json!({ "Name": "Watcher", "Components": focus });
        let watcher = yard.make("entity_spawn", watcher);
        yard.save();
        Self {
            yard,
            flag,
            watcher,
        }
    }
    fn create(&mut self) -> Value {
        let params = json!({ "Uuid": POST, "Path": NEW });
        self.yard.run("prefab_create", params)
    }
    fn focus(&self) -> Uuid {
        let watcher = self.yard.entity(&self.watcher);
        let focus = self.yard.world().expect::<DepthOfField>(watcher);
        focus.focus_target.unwrap().id
    }
    fn part(&self) -> String {
        let post = self.yard.entity(POST);
        let members = self.yard.world().prefab_instance_members(post);
        assert_eq!(members.len(), 1);
        members[0].to_string()
    }
}

#[test]
fn a_made_prefab_stands_where_its_entities_stood_and_undo_puts_them_back() {
    let mut tower = Tower::new();
    let before = tower.yard.capture();
    let created = tower.create();
    let yard = &tower.yard;
    assert!(yard.file_of(NEW).exists());
    assert_eq!(count(&created["EntityUuids"]), 2);
    let post = yard.entity(POST);
    assert!(yard.world().has::<Prefab>(post));
    assert_eq!(yard.world().expect::<Name>(post).name, "Post");
    assert_eq!(yard.x_of(POST), 5.0);
    assert!(!yard.has(&tower.flag));
    // The link goes on to the new flag.
    let part = tower.part();
    assert_eq!(tower.focus(), uuid(&part));
    assert_eq!(yard.world().name_of(yard.entity(&part)), "Flag");
    let watcher = uuid(&tower.watcher);
    assert!(yard.runtime().scene_edits().find(watcher).is_some());
    let steps = yard.commands().undo_stack().steps();
    let summary = steps.last().unwrap().summarize(yard.runtime());
    assert_eq!(summary.prefab_files, 1);

    let undone = tower.yard.undo();
    assert_eq!(count(&undone["Problems"]), 0);
    assert!(text(&undone["Summary"]).contains("1 prefab files restored"));
    assert!(!tower.yard.file_of(NEW).exists());
    assert_eq!(tower.focus(), uuid(&tower.flag));
    assert_eq!(tower.yard.capture(), before);
}

#[test]
fn a_prefab_that_cannot_be_made_changes_nothing() {
    let mut tower = Tower::new();
    tower.create();
    let yard = &mut tower.yard;
    let before = yard.capture();
    let again = "game://prefabs/again.prefab.json";
    for params in [
        // The file is there already.
        json!({ "Uuid": POST, "Path": LAMP }),
        // It is an instance already.
        json!({ "Uuid": POST, "Path": again }),
        json!({ "Uuid": "nope", "Path": again }),
        json!({ "Uuid": FENCE, "Path": again }),
        json!({ "Uuid": tower.watcher, "Path": "game://scenes/x.json" }),
        // It looks at an entity that would not be in the file.
        json!({ "Uuid": tower.watcher, "Path": again }),
    ] {
        yard.refusal("prefab_create", params);
        assert_eq!(yard.capture(), before);
    }
    assert!(!yard.file_of(again).exists());
}

#[test]
fn an_unpacked_instance_is_plain_entities_until_undo() {
    let mut tower = Tower::new();
    tower.create();
    tower.yard.save();
    let part = tower.part();
    let yard = &mut tower.yard;
    yard.refusal("prefab_unpack", json!({ "Uuid": part }));
    yard.run("prefab_unpack", json!({ "Uuid": POST }));
    assert!(!yard.world().has::<Prefab>(yard.entity(POST)));
    let edits = to_value(&yard.runtime().scene_edits().to_json());
    let edits = edits.to_string();
    assert!(edits.contains(&part), "{edits}");
    yard.save();
    let flag = yard.read_entity(crate::yard::YARD, "Flag");
    assert_eq!(flag["Uuid"], part);
    assert_eq!(flag["Components"]["ChildOf"]["Parent"], "Post");
    let post = yard.read_entity(crate::yard::YARD, "Post");
    assert!(post["Components"].get("Prefab").is_none());

    assert_eq!(count(&yard.undo()["Problems"]), 0);
    assert!(yard.world().has::<Prefab>(yard.entity(POST)));
    assert!(is_instance_part(yard.world(), yard.entity(&part)));
}

#[test]
fn undo_takes_away_the_folders_that_the_file_needed() {
    let mut yard = Yard::with_prefabs();
    let deep = json!({ "Uuid": POST, "Path": "game://prefabs/a/b/w.prefab.json" });
    yard.run("prefab_create", deep);
    assert!(yard.file_of("game://prefabs/a/b").exists());
    assert_eq!(count(&yard.undo()["Problems"]), 0);
    assert!(!yard.file_of("game://prefabs/a").exists());
    assert!(yard.file_of("game://prefabs").exists());
}

#[test]
fn undo_leaves_a_file_that_it_cannot_read_and_says_so() {
    let mut tower = Tower::new();
    tower.create();
    let file = tower.yard.file_of(NEW);
    std::fs::remove_file(&file).unwrap();
    std::fs::create_dir(&file).unwrap();
    let undone = tower.yard.undo();
    assert_ne!(count(&undone["Problems"]), 0);
    assert!(text(&undone["Problems"][0]).contains(NEW), "{undone}");
    assert!(file.is_dir());
}

#[test]
fn a_prefab_made_under_the_name_of_a_deleted_one_holds_the_new_entities() {
    let mut yard = Yard::with_prefabs();
    let components =
        json!({ "Transform": {}, "Mesh": { "MeshAssetPath": "engine://primitives/box" } });
    let crate_params = json!({ "Name": "Crate", "Components": components });
    let made = yard.make("entity_spawn", crate_params);
    yard.run("prefab_create", json!({ "Uuid": made, "Path": NEW }));
    yard.run("entity_despawn", json!({ "Uuid": made }));
    std::fs::remove_file(yard.file_of(NEW)).unwrap();
    yard.run("prefab_create", json!({ "Uuid": POST, "Path": NEW }));
    assert!(!yard.world().has::<Mesh>(yard.entity(POST)));
}

#[test]
fn an_entity_under_an_instance_is_no_part_of_it() {
    let mut yard = Yard::with_prefabs();
    let sign = json!({ "Name": "Sign", "Components": child_of(FIRST_LAMP) });
    let sign = yard.make("entity_spawn", sign);
    let bulb = yard.bulb_of(FIRST_LAMP);
    assert_ne!(bulb, BULB);
    let of_bulb = yard.patch(&bulb, at(0.5));
    let expected = json!({ "RootUuid": FIRST_LAMP, "Prefab": LAMP, "LiveInstances": 2 });
    assert_eq!(of_bulb["PrefabInstance"], expected);
    let of_root = yard.patch(FIRST_LAMP, at(3.0));
    assert_eq!(of_root["PrefabInstance"], expected);
    let of_sign = yard.patch(&sign, json!({ "Transform": {} }));
    assert!(of_sign.get("PrefabInstance").is_none());
    let sign = yard.world().expect::<ChildOf>(yard.entity(&sign));
    assert_eq!(sign.parent.unwrap().id, uuid(FIRST_LAMP));
}
