use plana_core::error::ErrorCode;
use plana_core::json::Json;
use plana_core::uuid::Uuid;
use plana_platform::files::{Files, MemoryFiles};
use plana_world::components::{ChildOf, Transform};
use plana_world::scene::{
    hot_reload_scene, load_scene, load_scene_file, resolve_file_names, scene_to_json, to_file_form,
};
use plana_world::world::World;

use crate::{fails, id_of, message, parse, uuid};

const KEEPER: &str = "8f0c2b1e-4b6d-4c3a-9e2f-0a1b2c3d4e5f";

fn scene_of(entities: &str) -> Json {
    parse(&format!(
        r#"{{"SchemaVersion": 5, "SceneName": "errors", "Entities": {entities}}}"#
    ))
}
fn with_keeper() -> World {
    let mut world = World::new(1);
    load_scene(
        &mut world,
        &scene_of(&format!(r#"[{{"Uuid": "{KEEPER}", "Name": "Keeper"}}]"#)),
    )
    .unwrap();
    world
}

#[test]
fn malformed_scenes_are_refused_and_leave_the_world_as_it_was() {
    let cases = [
        ("[]", "scene root must be a JSON object"),
        (
            r#"{"SchemaVersion": 5, "SceneName": 4, "Entities": []}"#,
            "scene.SceneName: must be a string",
        ),
        (r#"{"SchemaVersion": 5}"#, "scene.Entities: is required"),
        (
            r#"{"SchemaVersion": 5, "SceneNam": "Yard", "Entities": []}"#,
            "SceneNam",
        ),
        (
            r#"{"SchemaVersion": 5, "Entities": [3]}"#,
            "scene.Entities[0] must be an object",
        ),
    ];
    let entities = [
        (
            r#"[{"Uuid": "not-a-uuid"}]"#,
            "scene.Entities[0].Uuid: 'not-a-uuid' is not a valid uuid",
        ),
        (
            r#"[{"Name": 7}]"#,
            "scene.Entities[0].Name: must be a string",
        ),
        (r#"[{"Name": "Lamp", "Componets": {}}]"#, "Componets"),
        (r#"[{"Tag": "Player"}]"#, "migrate_scenes.py"),
        ("[{}]", "has no uuid"),
        (r#"[{"Name": "Twin"}, {"Name": "Twin"}]"#, "has no uuid"),
        (
            r#"[{"Components": []}]"#,
            "scene.Entities[0].Components: must be a JSON object",
        ),
    ];
    let whole = cases
        .iter()
        .map(|(text, expected)| (parse(text), *expected));
    for (file, expected) in whole.chain(
        entities
            .iter()
            .map(|(text, expected)| (scene_of(text), *expected)),
    ) {
        let mut world = with_keeper();
        fails(
            load_scene(&mut world, &file),
            ErrorCode::InvalidData,
            expected,
        );
        fails(
            hot_reload_scene(&mut world, &file, None),
            ErrorCode::InvalidData,
            expected,
        );
        assert!(world.entities().count() == 1 && world.find_by_name("Keeper").is_some());
    }
    let mut world = World::new(1);
    load_scene(&mut world, &scene_of(r#"[{"Name": "Bare"}]"#)).unwrap();
    assert!(world.find_by_name("Bare").is_some());
}

#[test]
fn files_that_are_missing_or_not_json_do_not_load() {
    let files = MemoryFiles::default();
    files
        .write("game://scenes/broken.scene.json", "{ not json")
        .unwrap();
    let mut world = with_keeper();
    let missing = load_scene_file(&mut world, &files, "game://scenes/missing.scene.json");
    fails(missing, ErrorCode::NotFound, "file not found");
    let broken = load_scene_file(&mut world, &files, "game://scenes/broken.scene.json");
    fails(
        broken,
        ErrorCode::InvalidData,
        "is not valid JSON: parse error at line",
    );
    assert!(world.find_by_name("Keeper").is_some());
}

#[test]
fn a_uuid_comes_from_the_name_and_a_link_may_be_a_name() {
    let file = scene_of(&format!(
        r#"[{{"Name": "Lobby"}},
            {{"Name": "Desk", "Components": {{"ChildOf": {{"Parent": "Lobby"}}}}}},
            {{"Uuid": "{KEEPER}", "Name": "Renamed"}},
            {{"Name": "Chair", "Components": {{"ChildOf": {{"Parent": "Renamed"}}}}}}]"#
    ));
    let mut world = World::new(0x4E41);
    load_scene(&mut world, &file).unwrap();
    let find = |name| world.find_by_name(name).unwrap();
    // Same value as scripts/content/entity_uuid.py.
    assert_eq!(
        id_of(&world, find("Lobby")),
        uuid("e1dec2c7-2bcb-5693-9859-a75c67bec62f")
    );
    assert_eq!(id_of(&world, find("Desk")), Uuid::from_name("Desk"));
    let parent_of = |name| world.expect::<ChildOf>(find(name)).parent.unwrap().id;
    assert_eq!(
        (parent_of("Desk"), parent_of("Chair")),
        (Uuid::from_name("Lobby"), uuid(KEEPER))
    );

    for entry in scene_to_json(&world)["Entities"].elements() {
        let name = entry.str_or("Name", "");
        assert_eq!(entry.contains("Uuid"), name == "Renamed");
        let parent = entry["Components"]["ChildOf"].str_or("Parent", "none");
        assert_eq!(
            parent,
            match name {
                "Desk" => "Lobby",
                "Chair" => "Renamed",
                _ => "none",
            }
        );
    }

    let title =
        r#"[{"Name": "root"}, {"Name": "title", "Components": {"ChildOf": {"Parent": "root"}}}]"#;
    let mut scoped = scene_of(title);
    let prefix = "game://ui/hud.ui.json#";
    resolve_file_names(&world, &mut scoped, prefix).unwrap();
    let root = Uuid::from_name("game://ui/hud.ui.json#root").to_string();
    let parent = |scene: &Json| {
        scene["Entities"][1]["Components"]["ChildOf"]
            .str_or("Parent", "")
            .to_owned()
    };
    assert_eq!(
        (scoped["Entities"][0].str_or("Uuid", ""), parent(&scoped)),
        (&*root, root.clone())
    );
    to_file_form(&world, &mut scoped, prefix);
    assert!(
        scoped["Entities"]
            .elements()
            .iter()
            .all(|entry| !entry.contains("Uuid"))
    );
    assert_eq!(parent(&scoped), "root");
}

#[test]
fn a_link_written_as_the_nil_uuid_is_none_and_no_name() {
    let mut world = World::new(1);
    let entities = r#"[{"Name": "Lamp", "Components": {
        "ChildOf": {"Parent": "00000000-0000-0000-0000-000000000000"}, "Transform": {}}}]"#;
    load_scene(&mut world, &scene_of(entities)).unwrap();
    let lamp = world.find_by_name("Lamp").unwrap();
    assert!(world.expect::<ChildOf>(lamp).parent.is_none());
}

#[test]
fn a_link_to_an_unknown_or_shared_name_is_refused() {
    let desk = r#"{"Name": "Desk", "Components": {"ChildOf": {"Parent": "Lobby"}}}"#;
    let refusal = |entities: String| {
        let mut world = with_keeper();
        let error = message(load_scene(&mut world, &scene_of(&entities)));
        assert_eq!(world.entities().count(), 1);
        error
    };
    let unknown =
        "'Desk': ChildOf.Parent 'Lobby' is neither a uuid nor the name of an entity of this file";
    assert!(refusal(format!("[{desk}]")).contains(unknown));
    let shared = refusal(format!(
        r#"[{{"Name": "Lobby"}}, {{"Name": "Lobby"}}, {desk}]"#
    ));
    assert!(shared.contains("'Lobby' names more than one entity of this file"));
    let nested = desk.replace(r#""Lobby""#, r#"{"Name": "Lobby"}"#);
    assert!(refusal(format!("[{nested}]")).contains("ChildOf.Parent: expected UUID string"));
}

#[test]
fn hot_reload_keeps_a_live_component_and_removes_one_the_file_dropped() {
    use plana_world::components::{Camera, DepthOfField};
    let first = scene_of(r#"[{"Name": "Target", "Components": {"Transform": {}, "Camera": {}}}]"#);
    let second = scene_of(r#"[{"Name": "Target", "Components": {"Transform": {}}}]"#);
    let mut world = World::new(1);
    load_scene(&mut world, &first).unwrap();
    let target = world.find_by_name("Target").unwrap();
    world.insert(target, DepthOfField::default());
    hot_reload_scene(&mut world, &second, Some(&first)).unwrap();
    assert!(world.has::<DepthOfField>(target) && !world.has::<Camera>(target));
    assert!(world.has::<Transform>(target));
}
