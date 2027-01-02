use std::cell::Cell;

use plana_core::error::{ErrorCode, Result};
use plana_core::files::Files;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::logging::capture;
use plana_world::components::{Camera, ChildOf, DepthOfField, Mesh, Transform};
use plana_world::entity::{EntityId, EntityRef};
use plana_world::prefab::Prefab;
use plana_world::prefab::authoring::{
    apply_instance_edits, put_edits_into_scene, take_instance_edits,
};
use plana_world::scene::edits::SceneEditSet;
use plana_world::scene::{hot_reload_scene, load_scene, scene_to_json};
use plana_world::{Component, Reflect};

use crate::{Content, fails, id_of, message, parse, prefab_path, uuid};

const TURRET: &str = r#"{"schema_version": 5, "entities": [
    {"uuid": "0a1b2c3d-4e5f-4a6b-8c7d-9e0f1a2b3c4d", "name": "Turret", "components": {
        "Transform": {"position": [0.0, 5.0, 0.0]}, "Mesh": {"mesh_asset_path": "engine://primitives/box"}}},
    {"uuid": "1b2c3d4e-5f6a-4b7c-9d8e-0f1a2b3c4d5e", "name": "Barrel", "components": {
        "Transform": {"position": [0.0, 1.0, 0.0]},
        "ChildOf": {"parent": "0a1b2c3d-4e5f-4a6b-8c7d-9e0f1a2b3c4d"}}}]}"#;
const SPOTTER: &str = r#"{"schema_version": 5, "entities": [
    {"uuid": "4e5f6a7b-8c9d-4eaf-8b01-3c4d5e6f7081", "name": "Spotter", "components": {
        "Transform": {}, "Camera": {}, "DepthOfField": {"aperture_f_stop": 4.0}}}]}"#;
const BARREL: &str = "1b2c3d4e-5f6a-4b7c-9d8e-0f1a2b3c4d5e";
const FIRST: &str = "2c3d4e5f-6a7b-4c8d-8e9f-1a2b3c4d5e6f";
const SECOND: &str = "3d4e5f6a-7b8c-4d9e-9fa0-2b3c4d5e6f70";
const TARGET: &str = "5f6a7b8c-9dae-4fb0-9c12-4d5e6f708192";

#[derive(Clone, Debug, Reflect, Component)]
struct GuardList {
    guards: Vec<EntityRef>,
}

fn turrets() -> Content {
    Content::new(&[("turret", &parse(TURRET)), ("spotter", &parse(SPOTTER))])
}
fn scene_of(entities: &[Json]) -> Json {
    json_object! { "schema_version": 5, "scene_name": "Yard", "entities": Json::Array(entities.to_vec()) }
}
fn turret(id: &str, name: &str, x: f64) -> Json {
    parse(&format!(
        r#"{{"uuid": "{id}", "name": "{name}", "components": {{
            "Transform": {{"position": [{x:?}, 0.0, 0.0]}},
            "Prefab": {{"path": "game://prefabs/turret.prefab.json"}}}}}}"#
    ))
}
fn spotter(lens: Option<&str>) -> Json {
    let mut entry = parse(&format!(
        r#"{{"uuid": "{FIRST}", "name": "SpotterA", "components": {{
            "Transform": {{"position": [1.0, 0.0, 0.0]}},
            "Prefab": {{"path": "game://prefabs/spotter.prefab.json"}}}}}}"#
    ));
    if let Some(lens) = lens {
        entry["components"].set("DepthOfField", parse(lens));
    }
    entry
}
fn target() -> Json {
    json_object! { "uuid": TARGET, "name": "Target", "components": parse(r#"{"Transform": {}}"#) }
}
fn focus() -> String {
    format!(r#"{{"focus_target": "{TARGET}"}}"#)
}
fn barrel(content: &mut Content, root: &str) -> Option<EntityId> {
    let template = content.world.load_prefab(&prefab_path("turret")).unwrap();
    content
        .world
        .entities()
        .find_by_uuid(template.instance_uuid(uuid(root), uuid(BARREL)))
}
fn saved(content: &Content, name: &str) -> Json {
    let scene = scene_to_json(&content.world);
    let entry = scene["entities"]
        .elements()
        .iter()
        .find(|entry| entry.str_or("name", "") == name);
    entry.unwrap()["components"].clone()
}

#[derive(Default)]
struct CountedReads(Cell<usize>);

impl Files for CountedReads {
    fn read(&self, _path: &str) -> Result<Vec<u8>> {
        self.0.set(self.0.get() + 1);
        Ok(TURRET.into())
    }
    fn write(&self, _path: &str, _text: &str) -> Result<()> {
        unreachable!("only read")
    }
    fn list(&self, _folder: &str, _suffix: &str) -> Vec<String> {
        Vec::new()
    }
}

#[test]
fn a_scene_without_edits_reads_no_prefab_before_it_loads() {
    let (content, files) = (turrets(), CountedReads::default());
    let scene = scene_of(&[
        turret(FIRST, "TurretA", 3.0),
        turret(SECOND, "TurretB", 6.0),
    ]);
    let edited = put_edits_into_scene(
        &content.world,
        &files,
        scene.clone(),
        SceneEditSet::default(),
    );
    assert!(edited.scene == scene && edited.instance_edits.is_empty());
    assert_eq!(files.0.get(), 0);
}

#[test]
fn loading_brings_in_each_instance_and_saving_writes_only_its_root() {
    let mut content = turrets();
    load_scene(
        &mut content.world,
        &scene_of(&[turret(FIRST, "TurretA", 3.0)]),
    )
    .unwrap();
    assert_eq!(content.world.entities().count(), 2);
    let root = content.find(FIRST).unwrap();
    let place = content.world.expect::<Transform>(root).position;
    assert_eq!(
        (content.world.name_of(root), place.x, place.y),
        ("TurretA", 3.0, 0.0)
    );
    assert!(content.world.has::<Mesh>(root));
    let of_first = barrel(&mut content, FIRST).unwrap();
    assert_eq!(
        content.world.expect::<ChildOf>(of_first).parent.unwrap().id,
        uuid(FIRST)
    );

    let scene = scene_to_json(&content.world);
    assert_eq!(scene["entities"].elements().len(), 1);
    let components = saved(&content, "TurretA");
    assert!(
        components.contains("Prefab")
            && components.contains("Transform")
            && !components.contains("Mesh")
    );
    load_scene(&mut content.world, &scene).unwrap();
    assert!(content.world.entities().count() == 2 && barrel(&mut content, FIRST).is_some());
}

#[test]
fn an_instance_root_with_values_of_its_own_does_not_load() {
    let mut content = turrets();
    content
        .world
        .spawn_with_uuid("Keeper", uuid(SECOND))
        .unwrap();
    let mut entry = turret(FIRST, "TurretA", 0.0);
    entry["components"].set("Mesh", json_object! { "cast_shadows": false });
    let error = load_scene(&mut content.world, &scene_of(&[entry])).unwrap_err();
    assert_eq!(error.code, ErrorCode::InvalidData);
    assert!(
        error.message.contains("holds only reference fields")
            && error.message.contains("Mesh.cast_shadows")
    );
    assert!(
        content.world.entities().count() == 1 && content.world.find_by_name("Keeper").is_some()
    );
}

#[test]
fn a_scene_keeps_only_a_filled_link_list_of_an_instance_root() {
    let mut content = turrets();
    content.world.register_component::<GuardList>();
    load_scene(&mut content.world, &scene_of(&[target(), spotter(None)])).unwrap();
    let root = content.find(FIRST).unwrap();
    content.world.insert(root, GuardList::default());
    assert!(!saved(&content, "SpotterA").contains("GuardList"));
    let guard = EntityRef {
        id: uuid(TARGET),
        ..EntityRef::default()
    };
    content.world.insert(
        root,
        GuardList {
            guards: vec![guard],
        },
    );
    assert_eq!(
        saved(&content, "SpotterA")["GuardList"].to_compact_text(),
        r#"{"guards":["Target"]}"#
    );
    let scene = scene_to_json(&content.world);
    load_scene(&mut content.world, &scene).unwrap();
    let guards = &content
        .world
        .expect::<GuardList>(content.find(FIRST).unwrap())
        .guards;
    assert_eq!((guards.len(), guards[0].id), (1, uuid(TARGET)));
}

#[test]
fn a_scene_with_a_missing_prefab_loads_and_keeps_the_place() {
    let mut content = turrets();
    let mut entry = turret(FIRST, "TurretA", 6.0);
    entry["components"]["Prefab"].set("path", "game://prefabs/missing.prefab.json");
    let (loaded, lines) = capture(|| load_scene(&mut content.world, &scene_of(&[entry.clone()])));
    loaded.unwrap();
    assert!(!lines.is_empty() && content.world.entities().count() == 1);
    assert_eq!(
        &saved(&content, "TurretA")["Prefab"],
        &entry["components"]["Prefab"]
    );
    let root = content.find(FIRST).unwrap();
    assert_eq!(content.world.expect::<Transform>(root).position.x, 6.0);
}

#[test]
fn hot_reload_adds_and_removes_whole_instances() {
    let mut content = turrets();
    let [a, b] = [
        turret(FIRST, "TurretA", 0.0),
        turret(SECOND, "TurretB", 6.0),
    ];
    let files = [
        scene_of(std::slice::from_ref(&a)),
        scene_of(&[a, b.clone()]),
        scene_of(&[b]),
    ];
    load_scene(&mut content.world, &files[0]).unwrap();
    hot_reload_scene(&mut content.world, &files[1], Some(&files[0])).unwrap();
    assert_eq!(content.world.entities().count(), 4);
    assert!(barrel(&mut content, FIRST).is_some() && barrel(&mut content, SECOND).is_some());
    hot_reload_scene(&mut content.world, &files[2], Some(&files[1])).unwrap();
    assert!(content.world.entities().count() == 2 && barrel(&mut content, FIRST).is_none());
}

#[test]
fn a_scene_sets_the_links_of_an_instance_root_and_nothing_else() {
    let mut content = turrets();
    let scene = scene_of(&[target(), spotter(Some(&focus()))]);
    let check = |content: &Content| {
        let lens = content
            .world
            .expect::<DepthOfField>(content.find(FIRST).unwrap());
        assert_eq!(
            (lens.focus_target.unwrap().id, lens.aperture_f_stop),
            (uuid(TARGET), 4.0)
        );
    };
    load_scene(&mut content.world, &scene).unwrap();
    check(&content);
    let lens = saved(&content, "SpotterA")["DepthOfField"].to_compact_text();
    assert_eq!(lens, r#"{"focus_target":"Target"}"#);
    load_scene(&mut content.world, &scene_of(&[spotter(None)])).unwrap();
    assert!(!saved(&content, "SpotterA").contains("DepthOfField"));

    let mut reloaded = turrets();
    let before = scene_of(&[target()]);
    load_scene(&mut reloaded.world, &before).unwrap();
    hot_reload_scene(&mut reloaded.world, &scene, Some(&before)).unwrap();
    check(&reloaded);

    let mut refusal = |lens: &str| {
        message(load_scene(
            &mut content.world,
            &scene_of(&[target(), spotter(Some(lens))]),
        ))
    };
    let overriding = format!(r#"{{"focus_target": "{TARGET}", "aperture_f_stop": 1.4}}"#);
    assert!(refusal(&overriding).contains("DepthOfField.aperture_f_stop"));
    assert!(refusal("{}").contains("must name the reference fields"));
}

#[test]
fn instance_edits_a_scene_cannot_hold_are_taken_out_and_made_again() {
    let mut content = turrets();
    let scene = scene_of(&[target(), spotter(None), turret(SECOND, "TurretB", 6.0)]);
    load_scene(&mut content.world, &scene).unwrap();
    let watcher = content.find(FIRST).unwrap();
    let moved = barrel(&mut content, SECOND).unwrap();
    let world = &mut content.world;
    let mut edits = SceneEditSet::default();
    let lens = world.get_mut::<DepthOfField>(watcher).unwrap();
    lens.focus_target = Some(EntityRef {
        id: uuid(TARGET),
        ..EntityRef::default()
    });
    lens.aperture_f_stop = 8.0;
    edits.record_fields(
        world,
        watcher,
        "DepthOfField",
        &["focus_target", "aperture_f_stop"],
    );
    world
        .get_mut::<Transform>(moved)
        .unwrap()
        .edit(|place| place.position.y = 2.5);
    edits.record_fields(world, moved, "Transform", &["position"]);
    edits.record_component_removed(world, moved, "ChildOf");

    let taken = take_instance_edits(world, &*content.files, &mut edits);
    let of_watcher = &taken.find(uuid(FIRST)).unwrap().changed_fields;
    assert_eq!(
        (
            of_watcher.len(),
            of_watcher["DepthOfField"].to_compact_text()
        ),
        (1, r#"{"aperture_f_stop":8.0}"#.into())
    );
    let moved = id_of(world, moved);
    let of_barrel = taken.find(moved).unwrap();
    assert!(of_barrel.changed_fields["Transform"].contains("position"));
    assert!(of_barrel.removed_components.iter().eq(["ChildOf"]));
    assert_eq!(edits.iter().count(), 1);
    assert!(
        edits.find(uuid(FIRST)).unwrap().changed_fields["DepthOfField"].contains("focus_target")
    );

    let mut again = turrets();
    load_scene(&mut again.world, &scene).unwrap();
    apply_instance_edits(&mut again.world, &taken).unwrap();
    assert_eq!(
        again
            .world
            .expect::<DepthOfField>(again.find(FIRST).unwrap())
            .aperture_f_stop,
        8.0
    );
    let moved = again.world.entities().find_by_uuid(moved).unwrap();
    assert_eq!(again.world.expect::<Transform>(moved).position.y, 2.5);
    assert!(!again.world.has::<ChildOf>(moved));
}

#[test]
fn hot_reload_follows_an_entity_to_another_prefab_or_to_none() {
    let mut content = turrets();
    let mut plain = turret(FIRST, "Thing", 1.0);
    plain["components"].remove("Prefab");
    let [plain, as_turret, as_spotter] =
        [plain, turret(FIRST, "Thing", 1.0), spotter(None)].map(|entry| scene_of(&[entry]));
    let has = |content: &Content| {
        let thing = content.find(FIRST).unwrap();
        (
            content.world.has::<Mesh>(thing),
            content.world.has::<Camera>(thing),
        )
    };
    load_scene(&mut content.world, &plain).unwrap();
    hot_reload_scene(&mut content.world, &as_turret, Some(&plain)).unwrap();
    assert!(barrel(&mut content, FIRST).is_some() && has(&content) == (true, false));
    hot_reload_scene(&mut content.world, &as_spotter, Some(&as_turret)).unwrap();
    assert!(barrel(&mut content, FIRST).is_none() && has(&content) == (false, true));
    hot_reload_scene(&mut content.world, &as_turret, Some(&as_spotter)).unwrap();
    hot_reload_scene(&mut content.world, &plain, Some(&as_turret)).unwrap();
    assert_eq!(content.world.entities().count(), 1);
    assert!(!content.world.has::<Prefab>(content.find(FIRST).unwrap()));
}

#[test]
fn hot_reload_puts_back_the_prefabs_own_link_when_the_scene_drops_it() {
    let mut content = turrets();
    let linked = scene_of(&[spotter(Some(&focus())), target()]);
    let unlinked = scene_of(&[spotter(None), target()]);
    load_scene(&mut content.world, &linked).unwrap();
    let watcher = content.find(FIRST).unwrap();
    content
        .world
        .get_mut::<DepthOfField>(watcher)
        .unwrap()
        .aperture_f_stop = 9.0;
    hot_reload_scene(&mut content.world, &unlinked, Some(&linked)).unwrap();
    let lens = content.world.expect::<DepthOfField>(watcher);
    assert!(lens.focus_target.is_none() && lens.aperture_f_stop == 9.0);
}

#[test]
fn hot_reload_does_not_bring_back_what_is_gone_from_the_running_scene() {
    let mut content = turrets();
    let scene = |x| {
        scene_of(&[
            target(),
            turret(FIRST, "TurretA", x),
            turret(SECOND, "TurretB", 6.0),
        ])
    };
    load_scene(&mut content.world, &scene(0.0)).unwrap();
    for gone in [TARGET, FIRST] {
        let entity = content.find(gone).unwrap();
        content.world.despawn(entity);
    }
    hot_reload_scene(&mut content.world, &scene(3.0), Some(&scene(0.0))).unwrap();
    assert!(content.find(TARGET).is_none() && content.find(FIRST).is_none());
    assert!(barrel(&mut content, SECOND).is_some() && content.world.entities().count() == 2);
    fails(
        load_scene(&mut content.world, &parse("[]")),
        ErrorCode::InvalidData,
        "root",
    );
}

fn camera_with_pose(yaw: f32, size: f32) -> Json {
    let mut file = parse(SPOTTER);
    let transform = &mut file["entities"][0]["components"]["Transform"];
    transform.set("rotation", vec![0.0, yaw, 0.0]);
    transform.set("scale", vec![size; 3]);
    file
}

#[test]
fn prefab_placement_inherits_each_omitted_field_until_explicitly_set() {
    use plana_core::math::{Quat, Vec3, quat_from_pitch_yaw_roll_deg};
    let mut content = Content::new(&[("spotter", &camera_with_pose(25.0, 2.0))]);
    let mut camera = spotter(None);
    let original = scene_of(&[camera.clone()]);
    load_scene(&mut content.world, &original).unwrap();
    let root = content.find(FIRST).unwrap();
    let check = |world: &plana_world::world::World, yaw: f32, size: f32| {
        let t = world.expect::<Transform>(root);
        assert_eq!(t.position.x, 1.0);
        assert!(
            t.rotation
                .abs_diff_eq(quat_from_pitch_yaw_roll_deg(Vec3::Y * yaw), 0.00001)
        );
        assert_eq!(t.scale, Vec3::splat(size));
    };
    check(&content.world, 25.0, 2.0);
    let saved_pose = saved(&content, "SpotterA");
    assert_eq!(saved_pose["Transform"].members().len(), 1);
    camera["components"]["Transform"].set("rotation", vec![0.0; 3]);
    let rotated = scene_of(&[camera.clone()]);
    hot_reload_scene(&mut content.world, &rotated, Some(&original)).unwrap();
    content
        .world
        .reload_prefab(&prefab_path("spotter"), &camera_with_pose(60.0, 3.0))
        .unwrap();
    check(&content.world, 0.0, 3.0);
    camera["components"]["Transform"].set("scale", vec![1.0; 3]);
    let pinned = scene_of(&[camera]);
    hot_reload_scene(&mut content.world, &pinned, Some(&rotated)).unwrap();
    let file = scene_to_json(&content.world);
    let t = &file["entities"][0]["components"]["Transform"];
    assert!(t.contains("rotation") && t.contains("scale"));
    load_scene(&mut content.world, &file).unwrap();
    assert_eq!(
        content
            .world
            .expect::<Transform>(content.find(FIRST).unwrap())
            .rotation,
        Quat::IDENTITY
    );
    hot_reload_scene(&mut content.world, &original, Some(&file)).unwrap();
    let t = content
        .world
        .expect::<Transform>(content.find(FIRST).unwrap());
    assert!(
        t.rotation
            .abs_diff_eq(quat_from_pitch_yaw_roll_deg(Vec3::Y * 60.0), 0.00001)
    );
    assert_eq!(t.scale, Vec3::splat(3.0));
}

#[test]
fn prefab_placement_remembers_explicit_spawn_values_equal_to_defaults() {
    use plana_core::math::Vec3;
    use plana_world::prefab::{PendingSpawn, SpawnOptions};
    let mut content = Content::new(&[("spotter", &camera_with_pose(25.0, 1.0))]);
    content
        .world
        .spawn_prefab_now(PendingSpawn {
            root: uuid(FIRST),
            prefab: prefab_path("spotter"),
            options: SpawnOptions::default()
                .with_name("Original")
                .with_scale(Vec3::ONE),
        })
        .unwrap();
    let root = content.find(FIRST).unwrap();
    let parked = content.world.park(&[root]);
    let files = content.world.parked_files();
    let bytes = files.write(&parked);
    let restored = files
        .read(bytes.as_bytes(), parked.with_uuids().to_vec())
        .unwrap();
    content.world.unpark(&restored);
    let root = content.find(FIRST).unwrap();
    plana_world::prefab::authoring::duplicate_entities(&mut content.world, &[root]).unwrap();
    content
        .world
        .reload_prefab(&prefab_path("spotter"), &camera_with_pose(55.0, 2.0))
        .unwrap();
    let file = scene_to_json(&content.world);
    assert_eq!(file["entities"].elements().len(), 2);
    for entry in file["entities"].elements() {
        let pose = &entry["components"]["Transform"];
        assert!(!pose.contains("rotation"));
        assert_eq!(pose["scale"], parse("[1.0,1.0,1.0]"));
    }
}
