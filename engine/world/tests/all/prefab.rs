use plana_core::asset_path::{Prefab as PrefabKind, PrefabPath, check_form};
use plana_core::error::ErrorCode;
use plana_core::files::{Files, MemoryFiles};
use plana_core::json::Json;
use plana_core::logging::capture;
use plana_core::math::{Quat, Vec3, WorldPosition};
use plana_core::reflect::{FieldFilter, FieldValue};
use plana_core::uuid::Uuid;
use plana_world::components::{
    Camera, ChildOf, DepthOfField, GlobalTransform, Projection, Tag, Transform, Visibility,
    VisibilityMode,
};
use plana_world::entity::EntityRef;
use plana_world::prefab::authoring::{copy_entities, paste_entities};
use plana_world::prefab::{PendingSpawn, Prefab, PrefabTemplate, SpawnOptions, list_prefab_paths};
use plana_world::scene::{load_scene, scene_to_json};
use plana_world::world::{MAX_PARENT_DEPTH, World};
use plana_world::{Component, Reflect};

use crate::{
    Content, RigidBody, fails, id_of, link_to, message, parse, prefab_path, spawn_chain, uuid,
};

const ROOT: &str = "11111111-1111-4111-8111-111111111111";
const BARREL: &str = "22222222-2222-4222-8222-222222222222";
const SIGHT: &str = "33333333-3333-4333-8333-333333333333";
const OUTSIDE: &str = "44444444-4444-4444-8444-444444444444";

#[derive(Clone, Debug, Reflect, Component)]
struct WatchList {
    /// Uuids of them
    watched: Vec<EntityRef>,
}

const GUN: &str = r#"{"schema_version": 5, "entities": [
    {"uuid": "33333333-3333-4333-8333-333333333333", "name": "Sight", "components": {
        "Transform": {"position": [0.0, 1.0, 0.0]},
        "ChildOf": {"parent": "22222222-2222-4222-8222-222222222222"},
        "Camera": {},
        "DepthOfField": {"focus_target": "22222222-2222-4222-8222-222222222222"}}},
    {"uuid": "22222222-2222-4222-8222-222222222222", "name": "Barrel", "components": {
        "Transform": {"position": [0.0, 1.0, 0.0]},
        "ChildOf": {"parent": "11111111-1111-4111-8111-111111111111"}}},
    {"uuid": "11111111-1111-4111-8111-111111111111", "name": "Gun", "components": {
        "Transform": {"position": [0.0, 1.0, 0.0]}}}]}"#;

fn guns() -> Content {
    Content::new(&[("gun", &parse(GUN))])
}
fn read(file: &Json) -> plana_core::error::Result<PrefabTemplate> {
    let mut content = guns();
    content.world.register_component::<WatchList>();
    PrefabTemplate::read_json(
        &content.world,
        &MemoryFiles::default(),
        &prefab_path("gun"),
        file,
    )
}
fn edited(edit: impl FnOnce(&mut Json)) -> Json {
    let mut file = parse(GUN);
    edit(&mut file);
    file
}
fn entry(file: &mut Json, place: usize) -> &mut Json {
    &mut file["entities"][place]
}
fn parts(file: &mut Json, place: usize) -> &mut Json {
    &mut entry(file, place)["components"]
}
fn pending(root: &str) -> PendingSpawn {
    PendingSpawn {
        prefab: prefab_path("gun"),
        root: uuid(root),
        options: SpawnOptions::default(),
    }
}

#[test]
fn a_checked_prefab_lists_the_root_first_and_parents_before_children() {
    let gun = read(&parse(GUN)).unwrap();
    let names: Vec<_> = gun.entities.iter().map(|entity| &*entity.name).collect();
    assert_eq!(names, ["Gun", "Barrel", "Sight"]);
    assert_eq!(
        (gun.entities[0].parent, gun.entities[1].parent),
        (None, Some(uuid(ROOT)))
    );
    assert_eq!(
        (gun.path.as_str(), gun.height),
        ("game://prefabs/gun.prefab.json", 2)
    );
    let changed = read(&edited(|file| entry(file, 1).set("name", "LongBarrel"))).unwrap();
    assert!(gun.content_hash != 0 && changed.content_hash != gun.content_hash);
}

#[test]
fn the_uuids_of_an_instance_come_from_its_root_and_links_follow() {
    let world = World::new(1);
    let gun = read(&parse(GUN)).unwrap();
    let [first_root, second_root] = ["first instance", "second instance"].map(Uuid::from_name);
    let first = gun.instance_entities(&world, first_root);
    assert_eq!(
        (first.len(), first[0].uuid, &*first[0].name),
        (3, first_root, "Gun")
    );
    let barrel = first[1].uuid;
    assert!(barrel != uuid(BARREL) && barrel == gun.instance_uuid(first_root, uuid(BARREL)));
    let link = |place: usize, component: &str, field| {
        first[place].components[component]
            .str_or(field, "")
            .to_owned()
    };
    assert_eq!(link(1, "ChildOf", "parent"), first_root.to_string());
    assert_eq!(link(2, "ChildOf", "parent"), barrel.to_string());
    assert_eq!(link(2, "DepthOfField", "focus_target"), barrel.to_string());
    assert_eq!(gun.instance_entities(&world, first_root), first);
    assert_ne!(gun.instance_entities(&world, second_root)[1].uuid, barrel);
}

#[test]
fn a_broken_prefab_is_refused_with_the_reason() {
    let refused = |expected: &str, edit: &dyn Fn(&mut Json)| {
        fails(
            read(&edited(|file| edit(file))),
            ErrorCode::InvalidData,
            expected,
        );
    };
    refused("schema_version must be 5", &|file| {
        file.set("schema_version", 4);
    });
    refused("entities", &|file| file.remove("entities"));
    refused("at least one entity", &|file| {
        file.set("entities", Json::array());
    });
    refused("instances", &|file| file.set("instances", Json::array()));
    refused("must be an object", &|file| {
        entry(file, 0).set("components", Json::array());
    });
    refused("uuid", &|file| {
        entry(file, 2).remove("uuid");
        entry(file, 2).remove("name");
    });
    refused("valid uuid", &|file| {
        entry(file, 2).set("uuid", "not-a-uuid");
    });
    refused("used by two entities", &|file| {
        entry(file, 0).set("uuid", BARREL);
    });
    refused("exactly one root", &|file| parts(file, 1).remove("ChildOf"));
    refused("not an entity of this prefab", &|file| {
        parts(file, 1)["ChildOf"].set("parent", OUTSIDE);
    });
    refused("cycle", &|file| {
        parts(file, 1)["ChildOf"].set("parent", SIGHT);
    });
    refused("NoSuchThing", &|file| {
        parts(file, 2).set("NoSuchThing", Json::object());
    });
    refused("do not nest", &|file| {
        parts(file, 2).set(
            "Prefab",
            parse(r#"{"path": "game://prefabs/scope.prefab.json"}"#),
        );
    });
    refused("only works on the prefab's root", &|file| {
        parts(file, 1).set("RigidBody", Json::object());
    });
    refused("DepthOfField.focus_target", &|file| {
        parts(file, 0)["DepthOfField"].set("focus_target", OUTSIDE);
    });
}

#[test]
fn a_prefab_path_says_where_prefabs_live() {
    let is_good = |path| check_form::<PrefabKind>(path).is_ok();
    for path in [
        "game://prefabs/ball.prefab.json",
        "engine://prefabs/props/crate.prefab.json",
        "engine://local/prefabs/stage/lights.prefab.json",
        "engine://editor/prefabs/prefab_thumbnail/sun_and_sky.prefab.json",
    ] {
        assert!(is_good(path), "{path}");
    }
    for path in [
        "prefabs/ball.prefab.json",
        "game://prefabs/ball.json",
        "game://prefabs/.prefab.json",
        "engine://local/scenes/lights.prefab.json",
        "engine://local/prefabs/.prefab.json",
    ] {
        assert!(!is_good(path), "{path}");
    }
    let error = message(check_form::<PrefabKind>("game://scenes/ball.prefab.json"));
    assert!(
        error.contains("engine://prefabs/, game://prefabs/ or engine://local/prefabs/"),
        "{error}"
    );
    let read = |value: Json| PrefabPath::from_json(&value, FieldFilter::All);
    let path = read(Json::from("game://prefabs/ball.prefab.json")).unwrap();
    assert_eq!(path.as_str(), "game://prefabs/ball.prefab.json");
    assert_eq!(
        path.to_json(FieldFilter::All),
        Json::from("game://prefabs/ball.prefab.json")
    );
    assert!(message(read(Json::from(3))).contains("prefab path"));
    assert!(message(read(Json::from("game://prefabs/ball.json"))).contains("is not a prefab path"));
}

#[test]
fn reading_a_file_names_the_path_in_every_error() {
    let content = guns();
    content
        .files
        .write("game://prefabs/broken.prefab.json", "{ not json")
        .unwrap();
    content.write(
        "two_roots",
        &edited(|file| parts(file, 1).remove("ChildOf")),
    );
    let read = |path: &str| {
        PrefabTemplate::read_file(
            &content.world,
            &*content.files,
            &PrefabPath::from_text(path),
        )
    };
    assert_eq!(
        read("game://prefabs/gun.prefab.json")
            .unwrap()
            .entities
            .len(),
        3
    );
    let missing = read("game://prefabs/missing.prefab.json");
    fails(
        missing,
        ErrorCode::NotFound,
        "'game://prefabs/missing.prefab.json' not found",
    );
    fails(
        read("game://prefabs/broken.prefab.json"),
        ErrorCode::InvalidData,
        "is not valid JSON",
    );
    let two_roots = read("game://prefabs/two_roots.prefab.json");
    fails(
        two_roots,
        ErrorCode::InvalidData,
        "prefab 'game://prefabs/two_roots.prefab.json': ",
    );
    fails(
        read("game://scenes/gun.scene.json"),
        ErrorCode::InvalidData,
        "is not a prefab path",
    );
}

#[test]
fn a_spawn_command_brings_the_whole_instance_in() {
    let mut content = guns();
    let world = &mut content.world;
    let mut options = SpawnOptions::at(WorldPosition::new(1.0, 2.0, 3.0))
        .edit_root::<Projection>(|lens| lens.near_plane_m = 0.5)
        .with_root(Camera::default())
        .with_root(Tag {
            tag: "Spawned".to_owned(),
        });
    options.scale = Some(Vec3::splat(2.0));
    options.name = "Gun7".to_owned();
    let root = world.commands().spawn_prefab(&prefab_path("gun"), options);
    assert!(world.entities().resolve(&root).is_none() && world.entities().count() == 0);

    world.apply_commands();
    let entity = world.entities().resolve(&root).unwrap();
    assert_eq!(
        (world.entities().count(), world.name_of(entity)),
        (3, "Gun7")
    );
    let place = world.expect::<Transform>(entity);
    assert_eq!((place.position.y, place.scale.x), (2.0, 2.0));
    assert_eq!(world.expect::<Prefab>(entity).path, prefab_path("gun"));
    assert_eq!(world.expect::<Projection>(entity).near_plane_m, 0.5);
    assert_eq!(world.expect::<Tag>(entity).tag, "Spawned");
    let barrel = world.find_by_name("Barrel").unwrap();
    assert!(
        world.expect::<ChildOf>(barrel).parent.unwrap().id == root.id
            && !world.has::<Prefab>(barrel)
    );
    let sight = world
        .expect::<GlobalTransform>(world.find_by_name("Sight").unwrap())
        .position;
    assert_eq!((sight.x, sight.y, sight.z), (1.0, 6.0, 3.0));

    let replay = guns().world;
    assert_eq!(
        replay
            .commands()
            .spawn_prefab(&prefab_path("gun"), SpawnOptions::default())
            .id,
        root.id
    );
    world.commands().despawn(entity);
    world.apply_commands();
    assert_eq!(world.entities().count(), 0);
}

#[test]
fn a_spawn_keeps_the_roots_own_rotation_and_scale_unless_it_gives_others() {
    let mut content = guns();
    let turned = parse(r#"{"rotation": [0.0, 90.0, 0.0], "scale": [3.0, 3.0, 3.0]}"#);
    content.write(
        "turned",
        &edited(|file| parts(file, 2).set("Transform", turned)),
    );
    let world = &mut content.world;
    let path = prefab_path("turned");
    let own = world
        .commands()
        .spawn_prefab(&path, SpawnOptions::at(WorldPosition::new(1.0, 0.0, 0.0)));
    let mut options = SpawnOptions::default();
    options.rotation = Some(Quat::default());
    options.scale = Some(Vec3::splat(1.0));
    let given = world.commands().spawn_prefab(&path, options);
    world.apply_commands();
    let place = |link| world.expect::<Transform>(world.entities().resolve(&link).unwrap());
    assert_eq!((place(own).position.x, place(own).scale.x), (1.0, 3.0));
    assert!(place(own).rotation.y.abs() > 0.7);
    assert_eq!((place(given).scale.x, place(given).rotation.y), (1.0, 0.0));
}

#[test]
fn commands_take_the_link_of_a_prefab_spawned_in_the_same_tick() {
    let mut world = guns().world;
    let gun = prefab_path("gun");
    let spawn = |world: &World, path: &PrefabPath| {
        world.commands().spawn_prefab(path, SpawnOptions::default())
    };
    let gone = spawn(&world, &gun);
    let kept = spawn(&world, &gun);
    world.commands().despawn(gone);
    world.commands().insert(
        kept,
        Visibility {
            value: VisibilityMode::Hidden,
        },
    );
    world.commands().insert(kept, Camera::default());
    world.commands().remove::<Camera, _>(kept);
    world.apply_commands();
    assert!(world.entities().resolve(&gone).is_none() && world.entities().count() == 3);
    let root = world.entities().resolve(&kept).unwrap();
    assert!(
        world.expect::<Visibility>(root).value == VisibilityMode::Hidden
            && !world.has::<Camera>(root)
    );

    let missing = spawn(&world, &prefab_path("missing"));
    world.commands().insert(missing, Camera::default());
    world.commands().despawn(missing);
    let ((), lines) = capture(|| world.apply_commands());
    assert_eq!((world.entities().count(), lines.len()), (3, 1), "{lines:?}");
}

#[test]
fn a_spawn_that_cannot_complete_creates_nothing() {
    let mut no_files = World::new(1);
    fails(
        no_files.spawn_prefab_now(pending(OUTSIDE)),
        ErrorCode::Unsupported,
        "no file system",
    );

    let mut world = guns().world;
    world.spawn_prefab_now(pending(OUTSIDE)).unwrap();
    let again = world.spawn_prefab_now(pending(OUTSIDE));
    fails(again, ErrorCode::Refused, "already used by entity 'Gun'");
    assert_eq!(world.entities().count(), 3);

    let mut world = guns().world;
    let template = world.load_prefab(&prefab_path("gun")).unwrap();
    let sight = template.instance_uuid(uuid(OUTSIDE), uuid(SIGHT));
    world.spawn_with_uuid("Squatter", sight).unwrap();
    assert!(message(world.spawn_prefab_now(pending(OUTSIDE))).contains("Squatter"));
    assert_eq!(world.entities().count(), 1);
}

#[test]
fn a_spawn_with_a_parent_attaches_the_root_or_spawns_nothing() {
    let mut world = guns().world;
    let holster = world.spawn_with_uuid("Holster", uuid(OUTSIDE)).unwrap();
    world.insert(holster, Transform::default());
    let under = |parent: EntityRef, options: SpawnOptions| PendingSpawn {
        options: {
            let mut options = options;
            options.parent = Some(parent);
            options
        },
        ..pending(ROOT)
    };
    let nobody = EntityRef {
        id: uuid(SIGHT),
        ..EntityRef::default()
    };
    fails(
        world.spawn_prefab_now(under(nobody, SpawnOptions::default())),
        ErrorCode::InvalidData,
        "parent",
    );
    let heavy = under(
        link_to(&world, holster),
        SpawnOptions::default().with_root(RigidBody::default()),
    );
    fails(
        world.spawn_prefab_now(heavy),
        ErrorCode::InvalidData,
        "RigidBody",
    );
    assert_eq!(world.entities().count(), 1);

    let options = SpawnOptions::at(WorldPosition::new(0.0, 0.1, 0.0));
    world
        .spawn_prefab_now(under(link_to(&world, holster), options))
        .unwrap();
    let root = world.entities().find_by_uuid(uuid(ROOT)).unwrap();
    assert_eq!(
        world.expect::<ChildOf>(root).parent.unwrap().id,
        uuid(OUTSIDE)
    );
    assert_eq!(world.expect::<Transform>(root).position.y, 0.1);
    world.despawn(holster);
    assert_eq!(world.entities().count(), 0);

    let chain = spawn_chain(&mut world, "Link", MAX_PARENT_DEPTH - 1);
    let below =
        |world: &World, place: usize| under(link_to(world, chain[place]), SpawnOptions::default());
    let max = MAX_PARENT_DEPTH as usize;
    let too_deep = below(&world, max - 2);
    fails(
        world.spawn_prefab_now(too_deep),
        ErrorCode::InvalidData,
        "deepest descendant",
    );
    let fits = below(&world, max - 3);
    world.spawn_prefab_now(fits).unwrap();
    assert_eq!(world.entities().count(), chain.len() + 3);
}

#[test]
fn each_link_of_a_list_follows_its_instance_and_must_be_in_the_prefab() {
    let mut world = World::new(1);
    world.register_component::<WatchList>();
    let watching = |second: &str| {
        edited(|file| {
            parts(file, 2)["WatchList"].set("watched", vec![BARREL, second]);
        })
    };
    let gun = read(&watching(SIGHT)).unwrap();
    let instance = gun.instance_entities(&world, Uuid::from_name("watching instance"));
    let expected = Json::from(vec![
        instance[1].uuid.to_string(),
        instance[2].uuid.to_string(),
    ]);
    assert_eq!(instance[0].components["WatchList"]["watched"], expected);
    let error = message(read(&watching(OUTSIDE)));
    assert!(
        error.contains("WatchList.watched[1]") && error.contains("not an entity of this prefab")
    );
}

#[test]
fn prefabs_are_listed_in_order() {
    let files = MemoryFiles::default();
    for path in [
        "game://prefabs/tree.prefab.json",
        "game://prefabs/props/lamp.prefab.json",
        "game://prefabs/notes.json",
        "game://scenes/level.prefab.json",
        "engine://prefabs/box.prefab.json",
    ] {
        files.write(path, "{}").unwrap();
    }
    let paths: Vec<_> = list_prefab_paths(&files)
        .iter()
        .map(|path| path.as_str().to_owned())
        .collect();
    assert_eq!(
        paths,
        [
            "engine://prefabs/box.prefab.json",
            "game://prefabs/props/lamp.prefab.json",
            "game://prefabs/tree.prefab.json"
        ]
    );
}

#[test]
fn a_link_inside_an_instance_is_live() {
    let mut world = guns().world;
    world.spawn_prefab_now(pending(OUTSIDE)).unwrap();
    let sight = world.find_by_name("Sight").unwrap();
    let barrel = world.find_by_name("Barrel").unwrap();
    assert_eq!(
        world.expect::<DepthOfField>(sight).focus_target.unwrap().id,
        id_of(&world, barrel)
    );
}

#[test]
fn a_component_is_read_from_the_root_of_a_prefab_without_spawning_it() {
    let mut content = guns();
    let world = &mut content.world;
    let transform: Transform = world.read_prefab_root(&prefab_path("gun")).unwrap();
    assert_eq!(transform.position, WorldPosition::new(0.0, 1.0, 0.0));
    assert_eq!(world.entities().all(), []);
    fails(
        world.read_prefab_root::<Camera>(&prefab_path("gun")),
        ErrorCode::NotFound,
        "its root has no Camera",
    );
    assert!(
        world
            .read_prefab_root::<Transform>(&prefab_path("none"))
            .is_err()
    );
}

const TURRET: &str = r#"{"schema_version": 5, "entities": [
    {"uuid": "11111111-1111-4111-8111-111111111111", "name": "Turret", "components": {"Transform": {}}},
    {"uuid": "22222222-2222-4222-8222-222222222222", "name": "Barrel", "components": {
        "Transform": {}, "ChildOf": {"parent": "11111111-1111-4111-8111-111111111111"}}}]}"#;

#[test]
fn a_pasted_instance_reads_a_prefab_that_this_world_has_not_read_yet() {
    let mut first = Content::new(&[("turret", &parse(TURRET))]);
    let path = prefab_path("turret");
    let root = first
        .world
        .commands()
        .spawn_prefab(&path, SpawnOptions::default());
    first.world.apply_commands();
    let root = first.world.entities().resolve(&root).unwrap();
    let copied = copy_entities(&first.world, &[root]).unwrap();

    let mut second = Content::new(&[("turret", &parse(TURRET))]);
    let pasted = paste_entities(&mut second.world, &copied, None).unwrap();
    assert_eq!(pasted.all.len(), 2);
    let saved = scene_to_json(&second.world);
    load_scene(&mut second.world, &saved).unwrap();
    assert_eq!(second.world.entities().count(), 2);

    let mut without_the_file = Content::new(&[]);
    assert!(paste_entities(&mut without_the_file.world, &copied, None).is_err());
    assert_eq!(without_the_file.world.entities().count(), 0);
}
