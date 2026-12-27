use std::collections::BTreeMap;

use plana_core::asset_path::PrefabPath;
use plana_core::error::ErrorCode;
use plana_core::json::Json;
use plana_core::math::Vec3;
use plana_core::reflect::FieldFilter;
use plana_core::uuid::Uuid;
use plana_world::components::{Camera, DepthOfField, Transform};
use plana_world::entity::EntityId;
use plana_world::prefab::Prefab;
use plana_world::prefab::authoring::{build_prefab_from_entities, paste_entities};
use plana_world::scene::edits::SceneEditSet;
use plana_world::world::World;

use crate::{attach, fails, id_of, link_to, parse};

fn statue_scene(statue: Uuid) -> Json {
    parse(&format!(
        r#"{{"SchemaVersion": 5, "Entities": [
            {{"Uuid": "{statue}", "Name": "Statue", "Components": {{"Transform": {{"Position": [5.0, 0.0, 0.0]}}}}}}]}}"#
    ))
}

#[test]
fn an_entity_replaced_under_its_own_uuid_takes_over_the_file_entry() {
    for removed in [false, true] {
        let statue = Uuid::new_random();
        let mut world = World::new(1);
        let mut edits = SceneEditSet::default();
        let original = world.spawn_with_uuid("Statue", statue).unwrap();
        edits.record_despawned(&world, original);
        world.despawn(original);
        let replacement = world.spawn_with_uuid("Statue", statue).unwrap();
        world.insert(replacement, Transform::default());
        edits.record_spawn(&world, replacement, None);
        if removed {
            edits.record_despawned(&world, replacement);
        }
        let mut scene = statue_scene(statue);
        assert_eq!(
            edits.apply_to(&mut scene),
            [] as [plana_core::uuid::Uuid; 0]
        );
        let entries = scene.get("Entities").elements();
        assert_eq!(entries.len(), usize::from(!removed));
        if let [entry] = entries {
            assert_eq!(entry.str_or("Uuid", ""), statue.to_string());
            assert_ne!(*entry, *statue_scene(statue).get("Entities").at(0));
        }
    }
}

#[test]
fn an_entity_spawned_and_removed_before_a_save_never_reaches_the_file() {
    let mut world = World::new(1);
    let mut edits = SceneEditSet::default();
    let brief = world.spawn("Brief");
    edits.record_spawn(&world, brief, None);
    edits.record_despawned(&world, brief);
    let mut scene = statue_scene(Uuid::new_random());
    let before = scene.clone();
    edits.apply_to(&mut scene);
    assert_eq!(scene, before);
    assert!(edits.is_empty() && edits.inspect().get("Entities").is_empty());
}

#[test]
fn a_component_removed_and_added_back_is_saved_whole() {
    let id = Uuid::new_random();
    let mut scene = statue_scene(id);
    let mut world = World::new(1);
    let statue = world.spawn_with_uuid("Statue", id).unwrap();
    world.insert(statue, Transform::at(5.0, 0.0, 0.0));
    let mut edits = SceneEditSet::default();
    world.remove::<Transform>(statue);
    edits.record_component_removed(&world, statue, "Transform");
    world.insert(
        statue,
        Transform {
            scale: Vec3::splat(2.0),
            ..Transform::default()
        },
    );
    edits.record_fields(&world, statue, "Transform", &["scale"]);
    edits.apply_to(&mut scene);
    let saved = scene
        .get("Entities")
        .at(0)
        .get("Components")
        .get("Transform")
        .clone();
    let live = world.entity_to_json(statue, FieldFilter::Saved);
    let live = live.get("Components").get("Transform");
    assert_eq!(
        (saved.get("Position"), saved.get("Scale")),
        (live.get("Position"), live.get("Scale"))
    );
}

#[test]
fn a_component_removed_from_a_new_instance_is_kept_as_a_removal() {
    let mut world = World::new(1);
    let mut edits = SceneEditSet::default();
    let root = world.spawn("Lamp");
    world.insert(root, Transform::default());
    world.insert(
        root,
        Prefab {
            path: PrefabPath::new("game://prefabs/lamp.prefab.json"),
        },
    );
    edits.record_spawn(&world, root, None);
    edits.record_component_removed(&world, root, "DepthOfField");
    assert!(
        edits
            .find(id_of(&world, root))
            .unwrap()
            .removed_components
            .contains("DepthOfField")
    );
}

#[test]
fn edits_come_back_from_their_json() {
    let mut world = World::new(1);
    let mut edits = SceneEditSet::default();
    let [moved, gone, new] = ["Moved", "Gone", "New"].map(|name| world.spawn(name));
    world.insert(moved, Transform::at(1.0, 2.0, 3.0));
    edits.record_fields(&world, moved, "Transform", &["Position"]);
    edits.record_component_removed(&world, moved, "Camera");
    edits.record_despawned(&world, gone);
    edits.record_spawn(&world, new, Some(Uuid::from_name("part")));
    let json = edits.to_json();
    let read = SceneEditSet::from_json(&json).unwrap();
    assert_eq!(read.to_json().to_canonical_text(), json.to_canonical_text());
    assert_eq!(read.iter().count(), 3);
}

fn tower() -> World {
    let mut world = World::new(1);
    let [root, lens] = ["Tower", "Lens"].map(|name| world.spawn(name));
    world.insert(root, Transform::at(5.0, 0.0, 0.0));
    world.insert(lens, Transform::at(0.0, 3.0, 0.0));
    world.insert(lens, Camera::default());
    attach(&mut world, lens, root);
    let focus_target = link_to(&world, root);
    world.insert(
        lens,
        DepthOfField {
            focus_target,
            ..DepthOfField::default()
        },
    );
    world
}

fn scale(world: &mut World, entity: EntityId, scale: Vec3) {
    let mut transform = world.get_mut::<Transform>(entity).unwrap();
    transform.edit(|transform| transform.scale = scale);
}

#[test]
fn save_as_prefab_writes_new_uuids_and_the_links_inside() {
    let world = tower();
    let root = world.find_by_name("Tower").unwrap();
    let prefab = build_prefab_from_entities(&world, root).unwrap();
    let [root_entry, lens] = prefab.get("Entities").elements() else {
        panic!("two entities")
    };
    let uuid = root_entry.str_or("Uuid", "");
    assert!(root_entry.str_or("Name", "") == "Tower" && uuid != id_of(&world, root).to_string());
    assert!(root_entry.get("Components").get("Transform").is_empty());
    assert!(!root_entry.get("Components").contains("ChildOf"));
    let lens = lens.get("Components");
    assert_eq!(lens.get("ChildOf").str_or("Parent", ""), uuid);
    assert_eq!(lens.get("DepthOfField").str_or("FocusTarget", ""), uuid);
    assert_eq!(
        lens.get("Transform").get("Position").at(1).as_f64(),
        Some(3.0)
    );
}

#[test]
fn save_as_prefab_refuses_links_out_of_the_selection() {
    let mut world = tower();
    let outside = world.spawn("Beacon");
    let lens = world.find_by_name("Lens").unwrap();
    let focus_target = link_to(&world, outside);
    world.insert(
        lens,
        DepthOfField {
            focus_target,
            ..DepthOfField::default()
        },
    );
    let root = world.find_by_name("Tower").unwrap();
    fails(
        build_prefab_from_entities(&world, root),
        ErrorCode::InvalidData,
        "outside the selection",
    );
    let gone = plana_world::entity::EntityId::default();
    fails(
        build_prefab_from_entities(&world, gone),
        ErrorCode::NotFound,
        "",
    );
}

#[test]
fn save_as_prefab_keeps_the_size_and_direction_of_its_root_and_not_its_place() {
    let mut world = tower();
    let root = world.find_by_name("Tower").unwrap();
    scale(&mut world, root, Vec3::new(2.0, 3.0, 2.0));
    let prefab = build_prefab_from_entities(&world, root).unwrap();
    let transform = prefab
        .get("Entities")
        .at(0)
        .get("Components")
        .get("Transform");
    assert_eq!(*transform, parse(r#"{"Scale": [2.0, 3.0, 2.0]}"#));
}

#[test]
fn a_copy_with_upper_case_uuids_is_pasted_links_included() {
    let mut world = tower();
    let root = world.find_by_name("Tower").unwrap();
    let upper = id_of(&world, root).to_string().to_uppercase();
    let lens = Uuid::from_name("lens");
    let copied = parse(&format!(
        r#"{{"Entities": [
            {{"Uuid": "{upper}", "Name": "Tower", "Root": true, "Components": {{}}}},
            {{"Uuid": "{lens}", "Name": "Lens", "Root": false,
              "Components": {{"Transform": {{}}, "ChildOf": {{"Parent": "{upper}"}}}}}}]}}"#
    ));
    let pasted = paste_entities(&mut world, &copied, None).unwrap();
    let ([pasted_root], [_, pasted_lens]) = (&pasted.roots[..], &pasted.all[..]) else {
        panic!("two entities, one of them a root")
    };
    assert_ne!(*pasted_root, root);
    assert_eq!(world.parent_of(*pasted_lens), Some(*pasted_root));
}

#[test]
fn a_copy_that_names_an_entity_twice_is_refused() {
    let mut world = tower();
    let before = world.entities().all().len();
    let entry = r#"{"Uuid": "00000000-0000-4000-8000-00000000c001", "Name": "Twin", "Root": true, "Components": {}}"#;
    let copied = parse(&format!(r#"{{"Entities": [{entry}, {entry}]}}"#));
    fails(
        paste_entities(&mut world, &copied, None),
        ErrorCode::InvalidData,
        "copied twice",
    );
    assert_eq!(world.entities().all().len(), before);
}

#[test]
fn an_edit_that_ends_at_the_saved_value_is_forgotten() {
    let saved = tower();
    let mut world = tower();
    let root = world.find_by_name("Tower").unwrap();
    let uuid = id_of(&world, root);
    let mut edits = SceneEditSet::default();
    scale(&mut world, root, Vec3::new(2.0, 2.0, 2.0));
    edits.record_fields(&world, root, "Transform", &["Position", "Scale"]);
    edits.record_name(&world, root);
    edits.forget_unchanged(&saved, uuid);
    let left = edits.find(uuid).unwrap();
    assert_eq!(left.name, None);
    let fields = left.changed_fields["Transform"].members();
    assert_eq!(fields.keys().collect::<Vec<_>>(), ["Scale"]);

    scale(&mut world, root, Vec3::splat(1.0));
    edits.record_fields(&world, root, "Transform", &["Scale"]);
    edits.forget_unchanged(&saved, uuid);
    assert!(edits.find(uuid).is_none());
}

#[test]
fn going_back_gives_the_named_entities_their_earlier_edits_and_leaves_the_others() {
    let mut world = tower();
    let [root, lens] = ["Tower", "Lens"].map(|name| world.find_by_name(name).unwrap());
    let mut edits = SceneEditSet::default();
    edits.record_fields(&world, root, "Transform", &["Position"]);
    let uuid = id_of(&world, root);
    let earlier = BTreeMap::from([(uuid, edits.find(uuid).unwrap().clone())]);
    scale(&mut world, root, Vec3::new(2.0, 2.0, 2.0));
    edits.record_fields(&world, root, "Transform", &["Scale"]);
    edits.record_fields(&world, lens, "Transform", &["Position"]);
    edits.go_back_to(&earlier);
    assert_eq!(edits.find(uuid), earlier.get(&uuid));
    assert!(edits.find(id_of(&world, lens)).is_some());
}

#[test]
fn a_save_writes_only_the_edited_field_and_keeps_what_changed_in_the_file() {
    let statue = Uuid::from_name("Statue");
    let mut in_file = statue_scene(statue);
    let mut world = World::new(1);
    plana_world::scene::load_scene(&mut world, &in_file).unwrap();
    let entity = world.entities().find_by_uuid(statue).unwrap();
    scale(&mut world, entity, Vec3::splat(2.0));
    let mut edits = SceneEditSet::default();
    edits.record_fields(&world, entity, "Transform", &["Scale"]);
    world.insert(entity, Transform::at(99.0, 0.0, 0.0));

    let text = in_file.to_canonical_text().replace("5.0", "7.0");
    in_file = parse(&text);
    assert_eq!(edits.apply_to(&mut in_file), []);
    let entry = in_file.get("Entities").at(0);
    assert_eq!(
        *entry.get("Components").get("Transform"),
        parse(r#"{"Position": [7.0, 0.0, 0.0], "Scale": [2.0, 2.0, 2.0]}"#)
    );
}
