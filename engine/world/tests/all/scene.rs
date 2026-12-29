use plana_core::error::ErrorCode;
use plana_core::json::Json;
use plana_core::uuid::Uuid;
use plana_world::components::{Camera, ChildOf, PointLight, Projection, Transform};
use plana_world::scene::{
    hot_reload_scene, load_scene, resolve_file_names, scene_to_json, to_file_form,
};
use plana_world::world::World;

use crate::{fails, id_of, message, parse, uuid};

const KEEPER: &str = "8f0c2b1e-4b6d-4c3a-9e2f-0a1b2c3d4e5f";

fn scene_of(entities: &str) -> Json {
    parse(&format!(
        r#"{{"schema_version": 5, "scene_name": "errors", "entities": {entities}}}"#
    ))
}
fn with_keeper() -> World {
    let mut world = World::new(1);
    load_scene(
        &mut world,
        &scene_of(&format!(r#"[{{"uuid": "{KEEPER}", "name": "Keeper"}}]"#)),
    )
    .unwrap();
    world
}

#[test]
fn malformed_scenes_are_refused_and_leave_the_world_as_it_was() {
    let cases = [
        ("[]", "scene root must be a JSON object"),
        (
            r#"{"schema_version": 5, "scene_name": 4, "entities": []}"#,
            "scene.scene_name: must be a string",
        ),
        (r#"{"schema_version": 5}"#, "scene.entities: is required"),
        (
            r#"{"schema_version": 5, "scene_nam": "Yard", "entities": []}"#,
            "scene_nam",
        ),
        (
            r#"{"schema_version": 5, "entities": [3]}"#,
            "scene.entities[0] must be an object",
        ),
    ];
    let entities = [
        (
            r#"[{"uuid": "not-a-uuid"}]"#,
            "scene.entities[0].uuid: 'not-a-uuid' is not a valid uuid",
        ),
        (
            r#"[{"name": 7}]"#,
            "scene.entities[0].name: must be a string",
        ),
        (r#"[{"name": "Lamp", "componets": {}}]"#, "componets"),
        (r#"[{"tag": "Player"}]"#, "migrate_scenes.py"),
        ("[{}]", "has no uuid"),
        (r#"[{"name": "Twin"}, {"name": "Twin"}]"#, "has no uuid"),
        (
            r#"[{"components": []}]"#,
            "scene.entities[0].components: must be a JSON object",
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
    load_scene(&mut world, &scene_of(r#"[{"name": "Bare"}]"#)).unwrap();
    assert!(world.find_by_name("Bare").is_some());
}

#[test]
fn a_uuid_comes_from_the_name_and_a_link_may_be_a_name() {
    let file = scene_of(&format!(
        r#"[{{"name": "Lobby"}},
            {{"name": "Desk", "components": {{"ChildOf": {{"parent": "Lobby"}}}}}},
            {{"uuid": "{KEEPER}", "name": "Renamed"}},
            {{"name": "Chair", "components": {{"ChildOf": {{"parent": "Renamed"}}}}}}]"#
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

    for entry in scene_to_json(&world)["entities"].elements() {
        let name = entry.str_or("name", "");
        assert_eq!(entry.contains("uuid"), name == "Renamed");
        let parent = entry["components"]["ChildOf"].str_or("parent", "none");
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
        r#"[{"name": "root"}, {"name": "title", "components": {"ChildOf": {"parent": "root"}}}]"#;
    let mut scoped = scene_of(title);
    let prefix = "game://ui/hud.ui.json#";
    resolve_file_names(&world, &mut scoped, prefix).unwrap();
    let root = Uuid::from_name("game://ui/hud.ui.json#root").to_string();
    let parent = |scene: &Json| {
        scene["entities"][1]["components"]["ChildOf"]
            .str_or("parent", "")
            .to_owned()
    };
    assert_eq!(
        (scoped["entities"][0].str_or("uuid", ""), parent(&scoped)),
        (&*root, root.clone())
    );
    to_file_form(&world, &mut scoped, prefix);
    assert!(
        scoped["entities"]
            .elements()
            .iter()
            .all(|entry| !entry.contains("uuid"))
    );
    assert_eq!(parent(&scoped), "root");
}

#[test]
fn a_link_written_as_the_nil_uuid_is_none_and_no_name() {
    let mut world = World::new(1);
    let entities = r#"[{"name": "Lamp", "components": {
        "ChildOf": {"parent": "00000000-0000-0000-0000-000000000000"}, "Transform": {}}}]"#;
    load_scene(&mut world, &scene_of(entities)).unwrap();
    let lamp = world.find_by_name("Lamp").unwrap();
    assert!(world.expect::<ChildOf>(lamp).parent.is_none());
}

#[test]
fn a_link_to_an_unknown_or_shared_name_is_refused() {
    let desk = r#"{"name": "Desk", "components": {"ChildOf": {"parent": "Lobby"}}}"#;
    let refusal = |entities: String| {
        let mut world = with_keeper();
        let error = message(load_scene(&mut world, &scene_of(&entities)));
        assert_eq!(world.entities().count(), 1);
        error
    };
    let unknown =
        "'Desk': ChildOf.parent 'Lobby' is neither a uuid nor the name of an entity of this file";
    assert!(refusal(format!("[{desk}]")).contains(unknown));
    let shared = refusal(format!(
        r#"[{{"name": "Lobby"}}, {{"name": "Lobby"}}, {desk}]"#
    ));
    assert!(shared.contains("'Lobby' names more than one entity of this file"));
    let nested = desk.replace(r#""Lobby""#, r#"{"name": "Lobby"}"#);
    assert!(refusal(format!("[{nested}]")).contains("ChildOf.parent: expected UUID string"));
}

#[test]
fn hot_reload_keeps_a_live_component_and_removes_one_the_file_dropped() {
    use plana_world::components::{Camera, DepthOfField};
    let first = scene_of(r#"[{"name": "Target", "components": {"Transform": {}, "Camera": {}}}]"#);
    let second = scene_of(r#"[{"name": "Target", "components": {"Transform": {}}}]"#);
    let mut world = World::new(1);
    load_scene(&mut world, &first).unwrap();
    let target = world.find_by_name("Target").unwrap();
    world.insert(target, DepthOfField::default());
    hot_reload_scene(&mut world, &second, Some(&first)).unwrap();
    assert!(world.has::<DepthOfField>(target) && !world.has::<Camera>(target));
    assert!(world.has::<Transform>(target));
}

#[test]
fn a_reload_leaves_away_a_component_that_the_game_removed() {
    let scene = |lumens: u32| {
        parse(&format!(
            r#"{{"schema_version": 5, "entities": [{{"name": "Lamp", "components": {{
                "Transform": {{}}, "PointLight": {{"intensity_lm": {lumens}.0, "range_m": 3.0}}}}}}]}}"#
        ))
    };
    let mut world = World::new(1);
    load_scene(&mut world, &scene(500)).unwrap();
    let lamp = world.find_by_name("Lamp").unwrap();
    assert_eq!(world.expect::<PointLight>(lamp).range_m, 3.0);
    world.remove::<PointLight>(lamp);
    hot_reload_scene(&mut world, &scene(900), Some(&scene(500))).unwrap();
    // Made again from the changed field alone, it would have the default range.
    assert!(world.get::<PointLight>(lamp).is_none());
}

#[test]
fn a_reload_keeps_the_component_rules() {
    let scene = |fov: u32| {
        parse(&format!(
            r#"{{"schema_version": 5, "entities": [{{"name": "Eye", "components": {{
                "Transform": {{}}, "Camera": {{}}, "Projection": {{"fov_y_deg": {fov}.0}}}}}}]}}"#
        ))
    };
    let mut world = World::new(1);
    load_scene(&mut world, &scene(40)).unwrap();
    let eye = world.find_by_name("Eye").unwrap();
    world.remove::<Projection>(eye);
    world.remove::<Camera>(eye);
    assert!(world.check_all_rules().is_ok());
    hot_reload_scene(&mut world, &scene(60), Some(&scene(40))).unwrap();
    // `Runtime` panics on this in a debug build.
    let rules = world.check_all_rules();
    assert!(rules.is_ok(), "{}", rules.unwrap_err().message);
}
