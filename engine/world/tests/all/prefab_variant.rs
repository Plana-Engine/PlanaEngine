use plana_core::error::Result;
use plana_core::files::Files;
use plana_core::json::Json;
use plana_core::uuid::Uuid;
use plana_world::components::Transform;
use plana_world::entity::EntityId;
use plana_world::prefab::variant::{
    check_variants, make_empty_variant, make_prefab_file, read_whole_prefab,
};
use plana_world::prefab::{PendingSpawn, PrefabEntity, PrefabTemplate, SpawnOptions};

use crate::{Content, attach, message, parse, prefab_path};

/// A post with a bulb that has a glow, and a plate.
const LAMP: &str = r#"{"schema_version": 5, "entities": [
    {"name": "Post", "components": {"Transform": {}, "DepthOfField": {"focus_target": "Bulb"}, "Camera": {}}},
    {"name": "Bulb", "components": {
        "Transform": {"position": [0.0, 2.0, 0.0]},
        "ChildOf": {"parent": "Post"},
        "Mesh": {"mesh_asset_path": "engine://primitives/sphere", "cast_shadows": false}}},
    {"name": "Glow", "components": {
        "Transform": {}, "ChildOf": {"parent": "Bulb"}, "PointLight": {"intensity_lm": 500.0}}},
    {"name": "Plate", "components": {"Transform": {}, "ChildOf": {"parent": "Post"}}}]}"#;

fn lamps() -> Content {
    Content::new(&[("lamp", &parse(LAMP))])
}
fn variant_of(base: &str, entities: &str) -> Json {
    let mut file = make_empty_variant(&prefab_path(base));
    file.set("entities", parse(entities));
    file
}
fn read(content: &Content, name: &str) -> Result<PrefabTemplate> {
    PrefabTemplate::read_file(&content.world, &*content.files, &prefab_path(name))
}
fn refusal(content: &Content, file: &Json) -> String {
    message(PrefabTemplate::read_json(
        &content.world,
        &*content.files,
        &prefab_path("red_lamp"),
        file,
    ))
}
fn find<'a>(prefab: &'a PrefabTemplate, name: &str) -> Option<&'a PrefabEntity> {
    prefab.entities.iter().find(|entity| entity.name == name)
}
fn entry<'a>(whole: &'a mut Json, name: &str) -> &'a mut Json {
    let place = whole["entities"]
        .elements()
        .iter()
        .position(|entry| entry.str_or("name", "") == name);
    &mut whole["entities"][place.expect(name)]
}
fn components<'a>(whole: &'a mut Json, name: &str) -> &'a mut Json {
    &mut entry(whole, name)["components"]
}
fn spawn(content: &mut Content, name: &str) -> EntityId {
    let root = Uuid::from_name(name);
    let pending = PendingSpawn {
        prefab: prefab_path(name),
        root,
        options: SpawnOptions::default(),
    };
    content.world.spawn_prefab_now(pending).unwrap();
    content.world.entities().find_by_uuid(root).unwrap()
}
fn bulb_height(content: &Content, root: EntityId) -> f64 {
    let world = &content.world;
    let parts = world.prefab_instance_members(root).into_iter();
    let bulb = parts
        .filter_map(|part| world.entities().find_by_uuid(part))
        .find(|&part| world.name_of(part) == "Bulb");
    world.expect::<Transform>(bulb.unwrap()).position.y
}

#[test]
fn everything_a_variant_does_not_name_comes_from_its_base() {
    let content = lamps();
    let mut file = variant_of(
        "lamp",
        r#"[{"name": "Bulb", "components": {"Mesh": {"mesh_asset_path": "engine://primitives/box"}}},
            {"name": "Post", "removed_components": ["DepthOfField"], "components": {"Tag": {"tag": "red"}}},
            {"name": "Hook", "components": {"Transform": {}, "ChildOf": {"parent": "Bulb"}}}]"#,
    );
    file.set("removed_entities", vec!["Plate"]);
    content.write("red_lamp", &file);
    let base = read(&content, "lamp").unwrap();
    let variant = read(&content, "red_lamp").unwrap();
    assert_eq!(
        base.bases,
        [] as [plana_core::asset_path::AssetPath<plana_core::asset_path::Prefab>; 0]
    );
    assert_eq!(
        (variant.bases.as_slice(), &variant.path),
        (&[prefab_path("lamp")][..], &prefab_path("red_lamp"))
    );
    assert_eq!(
        (variant.entities.len(), variant.root().uuid),
        (4, base.root().uuid)
    );
    let root = &variant.root().components;
    assert!(
        !root.contains("DepthOfField")
            && root.contains("Camera")
            && root["Tag"].str_or("tag", "") == "red"
    );
    let bulb = find(&variant, "Bulb").unwrap();
    let mesh = &bulb.components["Mesh"];
    assert_eq!(
        mesh.str_or("mesh_asset_path", ""),
        "engine://primitives/box"
    );
    assert_eq!(mesh["cast_shadows"].as_bool(), Some(false));
    assert_eq!(
        bulb.components["Transform"]["position"][1].as_f64(),
        Some(2.0)
    );
    assert!(find(&variant, "Glow").is_some() && find(&variant, "Plate").is_none());
    assert_eq!(find(&variant, "Hook").unwrap().parent, Some(bulb.uuid));

    let glow = r#"[{"name": "Glow", "components": {"PointLight": {"intensity_lm": 5.0}}}]"#;
    content.write("dark_red_lamp", &variant_of("red_lamp", glow));
    let second = read(&content, "dark_red_lamp").unwrap();
    assert_eq!(second.bases, [prefab_path("red_lamp"), prefab_path("lamp")]);
    let light = &find(&second, "Glow").unwrap().components["PointLight"]["intensity_lm"];
    assert_eq!((second.entities.len(), light.as_f64()), (4, Some(5.0)));
    assert_ne!(second.content_hash, variant.content_hash);
}

#[test]
fn what_does_not_fit_the_base_is_refused_with_the_reason() {
    let content = lamps();
    let of = |entities: &str| refusal(&content, &variant_of("lamp", entities));
    let error = of(r#"[{"name": "Blub", "components": {"Transform": {}}}]"#);
    assert!(error.contains("'Blub' matches no single entity") && error.contains("'Bulb'"));
    let error = of(r#"[{"name": "Bulb", "removed_components": ["PointLight"]}]"#);
    assert!(error.contains("PointLight, which the base prefab's entity does not have"));
    assert!(of(r#"[{"name": "Bulb"}, {"name": "Bulb"}]"#).contains("two entries change"));
    assert!(of(r#"[{"components": {}}]"#).contains("is missing: an entry names the entity"));
    let error = of(r#"[{"name": "Bulb", "components": {"Mesh": {"cast_shadow": true}}}]"#);
    assert!(error.contains("unknown field 'cast_shadow'"));

    let removing = |name| {
        let mut file = make_empty_variant(&prefab_path("lamp"));
        file.set("removed_entities", vec![name]);
        refusal(&content, &file)
    };
    assert!(removing("Blub").contains("no single entity of the base prefab"));
    assert!(removing("Post").contains("the root of the base prefab"));
    assert!(removing("Bulb").contains("DepthOfField.focus_target"));

    let empty = |base| refusal(&content, &make_empty_variant(&prefab_path(base)));
    assert!(empty("none").contains("base_prefab 'game://prefabs/none.prefab.json'"));
    assert!(empty("red_lamp").contains("leads back"));
    content.write(
        "dark_red_lamp",
        &make_empty_variant(&prefab_path("red_lamp")),
    );
    assert!(empty("dark_red_lamp").contains("leads back"));
    let mut not_a_variant = parse(LAMP);
    not_a_variant.set("removed_entities", vec!["Plate"]);
    assert!(refusal(&content, &not_a_variant).contains("removed_entities"));
}

/// The file that a save writes after `edit` changed the whole prefab.
fn save_edited(name: &str, edit: impl FnOnce(&mut Json)) -> Json {
    let content = lamps();
    content.write("red_lamp", &make_empty_variant(&prefab_path("lamp")));
    let (world, files, path) = (&content.world, &*content.files, prefab_path(name));
    let file = files.read_json(path.as_str()).unwrap();
    let mut whole = read_whole_prefab(world, files, &path, &file).unwrap();
    edit(&mut whole);
    let edited = PrefabTemplate::read_json(world, files, &prefab_path("lamp"), &whole).unwrap();
    let saved = make_prefab_file(world, files, &path, whole).unwrap();
    let back = PrefabTemplate::read_json(world, files, &path, &saved).unwrap();
    assert_eq!(back.entities.len(), edited.entities.len());
    for entity in &edited.entities {
        let same = find(&back, &entity.name).unwrap();
        assert_eq!((same.uuid, same.parent), (entity.uuid, entity.parent));
    }
    saved
}

#[test]
fn a_save_writes_only_what_differs_from_the_base() {
    assert_eq!(
        save_edited("red_lamp", |_| ()),
        make_empty_variant(&prefab_path("lamp"))
    );
    let saved = save_edited("red_lamp", |whole| {
        components(whole, "Bulb")["Mesh"].set("cast_shadows", true);
        components(whole, "Plate")["Transform"].set("scale", vec![1.0, 1.0, 1.0]);
    });
    let expected = r#"[{"name": "Bulb", "components": {"Mesh": {"cast_shadows": true}}}]"#;
    assert_eq!(saved["entities"], parse(expected));

    let saved = save_edited("red_lamp", |whole| {
        components(whole, "Post").remove("DepthOfField");
        let post = entry(whole, "Post").str_or("uuid", "").to_owned();
        let Json::Array(entities) = &mut whole["entities"] else {
            panic!()
        };
        entities.retain(|entry| !["Bulb", "Glow"].contains(&entry.str_or("name", "")));
        let hook = Uuid::from_name("Hook");
        entities.push(parse(&format!(
            r#"{{"uuid": "{hook}", "name": "Hook", "components": {{"ChildOf": {{"parent": "{post}"}}, "Transform": {{}}}}}}"#
        )));
    });
    assert_eq!(saved["removed_entities"], Json::from(vec!["Bulb"]));
    let expected = r#"[{"name": "Post", "removed_components": ["DepthOfField"]},
        {"name": "Hook", "components": {"ChildOf": {"parent": "Post"}, "Transform": {}}}]"#;
    assert_eq!(saved["entities"], parse(expected));

    let saved = save_edited("red_lamp", |whole| {
        let bulb = entry(whole, "Bulb").str_or("uuid", "").to_owned();
        entry(whole, "Bulb").set("name", "RedBulb");
        components(whole, "Plate")["ChildOf"].set("parent", bulb);
    });
    let expected = format!(
        r#"[{{"uuid": "{}", "name": "RedBulb"}},
            {{"name": "Plate", "components": {{"ChildOf": {{"parent": "RedBulb"}}}}}}]"#,
        Uuid::from_name("Bulb")
    );
    assert_eq!(saved["entities"], parse(&expected));
    assert_eq!(save_edited("lamp", |_| ()), parse(LAMP));
}

#[test]
fn a_change_of_the_base_reaches_live_instances_of_its_variants() {
    let mut content = lamps();
    let boxed = r#"[{"name": "Bulb", "components": {"Mesh": {"mesh_asset_path": "engine://primitives/box"}}}]"#;
    content.write("red_lamp", &variant_of("lamp", boxed));
    let high = r#"[{"name": "Bulb", "components": {"Transform": {"position": [0.0, 7.0, 0.0]}}}]"#;
    content.write("dark_red_lamp", &variant_of("red_lamp", high));
    let roots = ["lamp", "red_lamp", "dark_red_lamp"].map(|name| spawn(&mut content, name));
    let path = prefab_path("lamp");
    assert!(content.world.prefabs.contains(path.as_str()));
    let heights = |content: &Content| roots.map(|root| bulb_height(content, root));

    let mut taller = parse(LAMP);
    components(&mut taller, "Bulb")["Transform"].set("position", vec![0.0, 3.0, 0.0]);
    content.write("lamp", &taller);
    content.world.reload_prefab(&path, &taller).unwrap();
    assert_eq!(heights(&content), [3.0, 3.0, 7.0]);

    let mut without_bulb = parse(LAMP);
    components(&mut without_bulb, "Post").remove("DepthOfField");
    let Json::Array(entities) = &mut without_bulb["entities"] else {
        panic!()
    };
    entities.drain(1..3);
    let check =
        |content: &Content, file| check_variants(&content.world, &*content.files, &path, file);
    let error = message(check(&content, &without_bulb));
    assert!(error.contains("would break the variant 'game://prefabs/dark_red_lamp.prefab.json'"));
    check(&content, &parse(LAMP)).unwrap();
    content.write("lamp", &without_bulb);
    assert!(content.world.reload_prefab(&path, &without_bulb).is_err());
    assert_eq!(heights(&content), [3.0, 3.0, 7.0]);
}

#[test]
fn a_base_refuses_what_a_placed_instance_of_its_variant_cannot_hold() {
    let mut content = lamps();
    content.write("red_lamp", &variant_of("lamp", "[]"));
    let table = content.world.spawn("Table");
    content.world.insert(table, Transform::default());
    let red = spawn(&mut content, "red_lamp");
    attach(&mut content.world, red, table);
    let mut heavy = parse(LAMP);
    components(&mut heavy, "Post").set("RigidBody", Json::object());
    let path = prefab_path("lamp");
    let error = message(check_variants(
        &content.world,
        &*content.files,
        &path,
        &heavy,
    ));
    assert!(
        error.contains("RigidBody only works on an entity without a parent"),
        "{error}"
    );
    content.write("lamp", &heavy);
    assert!(content.world.reload_prefab(&path, &heavy).is_err());
    assert_eq!(bulb_height(&content, red), 2.0);
}

#[test]
fn a_library_that_read_only_the_variant_follows_its_base() {
    let mut content = lamps();
    content.write("red_lamp", &make_empty_variant(&prefab_path("lamp")));
    content.world.load_prefab(&prefab_path("red_lamp")).unwrap();
    let library = &mut content.world.prefabs;
    let [red, lamp, dark] =
        ["red_lamp", "lamp", "dark_red_lamp"].map(|name| prefab_path(name).as_str().to_owned());
    assert!(library.contains(&lamp) && !library.contains(&dark));
    assert_eq!(library.take_newly_read(), [red, lamp]);
}
