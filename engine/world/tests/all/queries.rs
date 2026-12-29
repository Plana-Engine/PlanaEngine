//! Queries give the same as a plain sorted map, whatever was added and removed before.

use std::collections::BTreeMap;

use plana_core::random::RandomStream;
use plana_world::entity::EntityId;
use plana_world::query::{Query, With, Without};
use plana_world::world::World;
use plana_world::{Component, Reflect};

#[derive(Clone, Debug, PartialEq, Reflect, Component)]
struct Common {
    value: i32,
}
#[derive(Clone, Debug, PartialEq, Reflect, Component)]
struct Half {
    value: i32,
}
#[derive(Clone, Debug, PartialEq, Reflect, Component)]
struct Rare {
    value: i32,
}

#[derive(Clone, Copy, Default)]
struct Expected {
    common: Option<i32>,
    half: Option<i32>,
    rare: Option<i32>,
}

fn check(world: &mut World, expected: &BTreeMap<EntityId, Expected>, gone: &[EntityId]) {
    let all = || expected.iter().map(|(&entity, has)| (entity, *has));

    let found: Vec<_> = world.query::<EntityId>().iter().collect();
    assert_eq!(found, all().map(|(entity, _)| entity).collect::<Vec<_>>());

    if let Some(pool) = world.pool_by_name("Common") {
        let with_common = all().filter(|(_, has)| has.common.is_some());
        let wanted: Vec<_> = with_common.map(|(entity, _)| entity).collect();
        let members = pool.members();
        assert_eq!(members.iter().collect::<Vec<_>>(), wanted);
        assert_eq!((members.len(), pool.len()), (wanted.len(), wanted.len()));
        assert_eq!(members.is_empty(), wanted.is_empty());
        assert_eq!(pool.is_empty(), wanted.is_empty());
    }

    let found: Vec<_> = world
        .query::<(EntityId, &Common, Option<&Half>)>()
        .iter()
        .map(|(entity, common, half)| (entity, common.value, half.map(|half| half.value)))
        .collect();
    let wanted: Vec<_> = all()
        .filter_map(|(entity, has)| Some((entity, has.common?, has.half)))
        .collect();
    assert_eq!(found, wanted);

    let mut query = world.split::<Query<(EntityId, &mut Half, &Rare), Without<Common>>>();
    let found: Vec<_> = query
        .iter_mut()
        .map(|(entity, half, rare)| (entity, half.value, rare.value))
        .collect();
    let wanted: Vec<_> = all()
        .filter(|(_, has)| has.common.is_none())
        .filter_map(|(entity, has)| Some((entity, has.half?, has.rare?)))
        .collect();
    assert_eq!(found, wanted);

    let found: Vec<_> = world
        .query_filtered::<(EntityId, Option<&Common>), (With<Rare>, Without<Half>)>()
        .into_iter()
        .map(|(entity, common)| (entity, common.map(|common| common.value)))
        .collect();
    let wanted: Vec<_> = all()
        .filter(|(_, has)| has.rare.is_some() && has.half.is_none())
        .map(|(entity, has)| (entity, has.common))
        .collect();
    assert_eq!(found, wanted);

    for (entity, has) in all() {
        assert_eq!(world.get::<Rare>(entity).map(|rare| rare.value), has.rare);
    }
    assert!(gone.iter().all(|&entity| !world.has::<Common>(entity)));
}

#[test]
fn a_query_matches_a_sorted_map_after_any_changes() {
    let mut world = World::new(1);
    let mut random = RandomStream::from_keys(&[7]);
    let mut expected = BTreeMap::<EntityId, Expected>::new();
    let mut gone = Vec::new();
    let mut saved = None;
    // More than 64 blocks of 64 entities, so that a rare component leaves whole groups of blocks out.
    for index in 0..9000 {
        let entity = world.spawn("");
        let rare = (index % 5000 == 0).then_some(index);
        if let Some(value) = rare {
            world.insert(entity, Rare { value });
        }
        expected.insert(
            entity,
            Expected {
                rare,
                ..Expected::default()
            },
        );
    }
    let mut alive: Vec<_> = expected.keys().copied().collect();
    for step in 0..60_000 {
        let place = random.next_u64() as usize % alive.len();
        let entity = alive[place];
        let has = expected.get_mut(&entity).unwrap();
        match random.next_u64() % 8 {
            0..=2 => {
                world.insert(entity, Common { value: step });
                has.common = Some(step);
            }
            3 | 4 => {
                world.insert(entity, Half { value: step });
                has.half = Some(step);
            }
            5 => {
                world.remove::<Half>(entity);
                has.half = None;
            }
            6 => {
                world.remove::<Common>(entity);
                has.common = None;
            }
            _ => {
                world.despawn(entity);
                expected.remove(&entity);
                gone.push(entity);
                // Some places stay empty for a while.
                if random.next_u64().is_multiple_of(4) {
                    alive.swap_remove(place);
                } else {
                    alive[place] = world.spawn("");
                    expected.insert(alive[place], Expected::default());
                }
            }
        }
        if step == 30_000 {
            saved = Some((world.capture_snapshot().unwrap(), expected.clone()));
        }
        if step % 5000 == 0 {
            check(&mut world, &expected, &gone);
        }
    }
    check(&mut world, &expected, &gone);
    let (snapshot, expected) = saved.unwrap();
    world.restore_snapshot(&snapshot).unwrap();
    check(&mut world, &expected, &[]);
    world.clear();
    check(&mut world, &BTreeMap::new(), &[]);
}

#[test]
fn a_component_that_may_be_missing_leaves_no_entity_out() {
    let mut world = World::new(1);
    let entity = world.spawn("");
    world.insert(entity, Common { value: 1 });
    let half = |world: &World| {
        let query = world.query::<(&Common, Option<&Half>)>();
        let (_, half) = query.get(entity).expect("it has what must be there");
        half.map(|half| half.value)
    };
    assert_eq!(half(&world), None);
    world.insert(entity, Half { value: 2 });
    assert_eq!(half(&world), Some(2));
}

#[test]
fn the_revision_goes_on_when_the_world_is_cleared() {
    let mut world = World::new(1);
    let entity = world.spawn("");
    world.insert(entity, Common { value: 1 });
    let revision = |world: &World| world.query::<&Common>().revision();
    let filled = revision(&world);
    world.clear();
    assert!(revision(&world) > filled);
}

#[test]
fn a_component_can_be_given_to_one_entity_after_the_other() {
    let mut world = World::new(1);
    for value in 0..5000 {
        let entity = world.spawn("");
        world.insert(entity, Common { value });
    }
    let query = world.query::<&Common>();
    assert!(query.iter().map(|common| common.value).eq(0..5000));
}

#[test]
fn taking_the_last_component_of_a_block_leaves_the_other_blocks_alone() {
    let mut world = World::new(1);
    let entities: Vec<_> = (0..200).map(|_| world.spawn("")).collect();
    // Each in another block of 64 entities.
    let [first, middle, last] = [entities[0], entities[100], entities[199]];
    for entity in [first, middle, last] {
        world.insert(entity, Rare { value: 1 });
    }
    world.remove::<Rare>(middle);
    let found: Vec<_> = world
        .query::<(EntityId, &Rare)>()
        .iter()
        .map(|(entity, _)| entity)
        .collect();
    assert_eq!(found, [first, last]);
    let mut query = world.split::<Query<(EntityId, &mut Rare)>>();
    let found: Vec<_> = query.iter_mut().map(|(entity, _)| entity).collect();
    assert_eq!(found, [first, last]);
}

#[derive(Clone, Debug, PartialEq, Reflect, Component)]
struct Shield {
    points: i32,
}
#[derive(Clone, Debug, PartialEq, Reflect, Component)]
struct Armor {
    points: i32,
}
#[derive(Clone, Debug, Reflect, Component)]
struct Downed {}

#[test]
fn an_optional_pair_gives_the_components_of_its_own_entity() {
    let mut world = World::new(1);
    let [only_armor, both] = ["only armor", "both"].map(|name| world.spawn(name));
    world.insert(only_armor, Armor { points: 100 });
    world.insert(both, Armor { points: 7 });
    world.insert(both, Shield { points: 1 });

    // One by one it is right.
    let query = world.query::<(EntityId, Option<(&Shield, &Armor)>)>();
    let (_, pair) = query.get(both).unwrap();
    assert_eq!(pair.map(|(_, armor)| armor.points), Some(7));
    let seen: Vec<_> = query
        .iter()
        .map(|(entity, pair)| (entity, pair.map(|(_, armor)| armor.points)))
        .collect();
    assert_eq!(seen, [(only_armor, None), (both, Some(7))]);

    // To write it must reach the right entity too.
    let mut query = world.split::<Query<(EntityId, Option<(&Shield, &mut Armor)>)>>();
    for (_, pair) in &mut query {
        if let Some((_, armor)) = pair {
            armor.points = 0;
        }
    }
    assert_eq!(world.expect::<Armor>(only_armor).points, 100);
    assert_eq!(world.expect::<Armor>(both).points, 0);
}

#[test]
fn a_query_does_not_find_an_entity_that_is_gone() {
    let mut world = World::new(1);
    let target = world.spawn("target");
    assert!(
        world
            .query_filtered::<EntityId, Without<Downed>>()
            .contains(target)
    );
    world.despawn(target);
    assert!(!world.entities().is_alive(target));
    let standing = world.query_filtered::<EntityId, Without<Downed>>();
    assert_eq!(standing.iter().count(), 0);
    assert!(!standing.contains(target));
    let shields = world.query::<(EntityId, Option<&Shield>)>();
    assert!(shields.get(target).is_none());
}
