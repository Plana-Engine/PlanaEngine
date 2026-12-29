use plana_core::bits::BitReader;
use plana_world::components::{NET_WRITE, Replicated, RuntimeSpawned, Transform};
use plana_world::entity::EntityId;
use plana_world::prefab::{PendingSpawn, SpawnOptions};
use plana_world::world::World;
use plana_world::{Component, Reflect};

use crate::{Content, id_of, parse, prefab_path, uuid};

#[derive(Clone, Debug, Reflect, Component)]
struct Health {
    #[field(default = 100, replicated)]
    points: i32,
    recovery_per_sec: f32,
}

#[derive(Clone, Debug, Reflect, Component)]
#[component(moves_entity = Self::is_moving)]
struct Body {
    dynamic: bool,
}
impl Body {
    fn is_moving(&self) -> bool {
        self.dynamic
    }
}

const JOINED: u32 = 2;

fn with(world: &mut World, name: &str, health: Option<i32>) -> EntityId {
    let entity = world.spawn(name);
    world.insert(entity, Transform::default());
    if let Some(points) = health {
        world.insert(
            entity,
            Health {
                points,
                ..Health::default()
            },
        );
    }
    entity
}

#[test]
fn what_changes_in_the_game_is_shared_and_scenery_is_not() {
    let mut world = World::new(1);
    let rock = with(&mut world, "Rock", None);
    let player = with(&mut world, "Player", Some(100));
    let [wall, barrel] = [("Wall", false), ("Barrel", true)].map(|(name, dynamic)| {
        let entity = with(&mut world, name, None);
        world.insert(entity, Body { dynamic });
        entity
    });
    world.share_all_with_peers(&NET_WRITE);
    let shared = [rock, player, wall, barrel].map(|entity| world.has::<Replicated>(entity));
    assert_eq!(shared, [false, true, false, true]);
}

#[test]
fn sharing_a_part_of_a_spawned_prefab_shares_what_was_spawned_above_it() {
    let prefab = parse(
        r#"{"schema_version": 5, "entities": [
        {"uuid": "11111111-1111-4111-8111-111111111111", "name": "Cart", "components": {"Transform": {}}},
        {"uuid": "22222222-2222-4222-8222-222222222222", "name": "Axle", "components": {
            "Transform": {}, "ChildOf": {"parent": "11111111-1111-4111-8111-111111111111"}}}]}"#,
    );
    let mut content = Content::new(&[("cart", &prefab)]);
    let world = &mut content.world;
    let road = with(world, "Road", None);
    let mut options = SpawnOptions::default();
    options.parent = Some(world.entities().make_ref(road));
    let cart = world.commands().spawn_prefab(&prefab_path("cart"), options);
    world.apply_commands();
    let cart = world.entities().resolve(&cart).unwrap();
    let axle = world.find_by_name("Axle").unwrap();
    assert!(world.has::<RuntimeSpawned>(axle));
    world.share_with_peers(&NET_WRITE, axle);
    let shared = [axle, cart, road].map(|entity| world.has::<Replicated>(entity));
    assert_eq!(shared, [true, true, false]);
}

#[test]
fn a_despawned_entity_leaves_its_last_values_while_they_are_kept() {
    let mut world = World::new(1);
    let [early, slime] = ["Early", "Slime"].map(|name| {
        let entity = with(&mut world, name, Some(7));
        world.insert(entity, Replicated::default());
        entity
    });
    let slime_uuid = id_of(&world, slime);
    world.despawn(early);
    world.keep_last_values(&NET_WRITE);
    world.despawn(slime);
    let alone = with(&mut world, "Rock", Some(3));
    world.despawn(alone);

    let kept = world.take_last_values(&NET_WRITE);
    let [last] = &kept[..] else {
        panic!("one entity was shared")
    };
    assert_eq!(last.entity, slime_uuid);
    let points = last
        .values
        .iter()
        .find(|value| value.field.key == "points")
        .unwrap();
    let mut reader = BitReader::new(points.bits.bytes());
    let mut read = Health::default();
    read.unpack_field(0, &mut reader);
    assert_eq!(read.points, 7);
    assert!(
        last.values
            .iter()
            .all(|value| value.field.key != "recovery_per_sec")
    );
}

#[test]
fn a_machine_that_joined_leaves_shared_entities_to_the_host() {
    let mut world = World::new(1);
    world.register_component::<Health>();
    world.set_local_peer(JOINED);
    let [shared, own] = ["Shared", "Own"].map(|name| with(&mut world, name, Some(100)));
    world.insert(shared, Replicated::default());
    for entity in [shared, own] {
        let commands = world.commands();
        commands.remove::<Health, _>(entity);
        commands.insert(entity, Body::default());
        world.apply_commands();
    }
    let has_health = [shared, own].map(|entity| world.has::<Health>(entity));
    assert_eq!(has_health, [true, false]);
    assert!(world.has::<Body>(shared), "it holds nothing that is shared");

    for entity in [shared, own] {
        world.commands().despawn(entity);
    }
    world.apply_commands();
    assert!(world.entities().is_alive(shared) && !world.entities().is_alive(own));
    assert!(world.get::<Replicated>(shared).unwrap().despawned_here);
}

#[test]
fn a_machine_that_joined_gets_shared_prefabs_only_from_the_host() {
    let entity = |health: &str| {
        parse(&format!(
            r#"{{"schema_version": 5, "entities": [
            {{"uuid": "11111111-1111-4111-8111-111111111111", "name": "Made",
              "components": {{"Transform": {{}}{health}}}}}]}}"#
        ))
    };
    let mut content = Content::new(&[
        ("slime", &entity(r#", "Health": {}"#)),
        ("spark", &entity("")),
    ]);
    let world = &mut content.world;
    world.register_component::<Health>();
    world.set_local_peer(JOINED);
    for prefab in ["slime", "spark"] {
        world
            .commands()
            .spawn_prefab(&prefab_path(prefab), SpawnOptions::default());
    }
    world.apply_commands();
    assert_eq!(world.entities().all().len(), 1, "the spark");

    let root = uuid("33333333-3333-4333-8333-333333333333");
    let spawn = PendingSpawn {
        prefab: prefab_path("slime"),
        root,
        options: SpawnOptions::default(),
    };
    world
        .spawn_from_peer(&NET_WRITE, spawn, |_, _| false)
        .unwrap();
    let slime = world.entities().find_by_uuid(root).unwrap();
    assert!(world.has::<Health>(slime) && world.has::<RuntimeSpawned>(slime));
}
