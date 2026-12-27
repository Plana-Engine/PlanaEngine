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
                alive[place] = world.spawn("");
                expected.insert(alive[place], Expected::default());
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
