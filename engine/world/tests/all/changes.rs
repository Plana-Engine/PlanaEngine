//! Following what changed, and that a sync which follows changes places everything like one that starts anew.

use plana_core::random::RandomStream;
use plana_core::uuid::Uuid;
use plana_world::changes::{EntityBlock, SeenChanges};
use plana_world::components::{
    ChildOf, GlobalTransform, GlobalVisibility, Tag, Transform, Visibility, VisibilityMode,
};
use plana_world::entity::{EntityId, EntityRef};
use plana_world::world::World;

use crate::{attach, parse};

fn spawn_places(world: &mut World, count: usize) -> Vec<EntityId> {
    let spawn = |index| {
        let entity = world.spawn("");
        world.insert(entity, Transform::at(index as f64, 0.0, 0.0));
        entity
    };
    (0..count).map(spawn).collect()
}
fn changed(world: &World, seen: &mut SeenChanges) -> Vec<EntityBlock> {
    seen.take_changed(&[&world.query::<(&Transform, Option<&Tag>)>()])
}

#[test]
fn a_change_marks_only_the_block_of_its_entity() {
    let mut world = World::new(1);
    let entities = spawn_places(&mut world, 200);
    let mut seen = SeenChanges::default();
    let block = |place: usize| EntityBlock::of(entities[place]);
    assert_eq!(
        changed(&world, &mut seen),
        [block(0), block(64), block(128), block(192)]
    );
    assert_eq!(changed(&world, &mut seen), []);

    world
        .get_mut::<Transform>(entities[70])
        .unwrap()
        .edit(|place| place.position.y = 1.0);
    assert_eq!(changed(&world, &mut seen), [block(64)]);
    // The same value again is no change.
    world.insert(entities[3], Transform::at(3.0, 0.0, 0.0));
    assert_eq!(changed(&world, &mut seen), []);

    world.insert(entities[3], Tag::default());
    assert_eq!(changed(&world, &mut seen), [block(0)]);
    world.get_mut::<Tag>(entities[3]).unwrap();
    assert_eq!(changed(&world, &mut seen), [block(0)]);
    world.remove::<Tag>(entities[3]);
    assert_eq!(changed(&world, &mut seen), [block(0)]);
    world.despawn(entities[199]);
    assert_eq!(changed(&world, &mut seen), [block(192)]);
}

#[test]
fn everything_counts_as_changed_after_a_clear_and_a_restore() {
    let mut world = World::new(1);
    spawn_places(&mut world, 100);
    let mut seen = SeenChanges::default();
    let saved = world.capture_snapshot().unwrap();
    assert_eq!(changed(&world, &mut seen).len(), 2);
    world.restore_snapshot(&saved).unwrap();
    assert_eq!(changed(&world, &mut seen).len(), 2);
    world.clear();
    assert_eq!(changed(&world, &mut seen).len(), 2);
}

#[test]
fn a_query_goes_through_one_block() {
    let mut world = World::new(1);
    let entities = spawn_places(&mut world, 200);
    let query = world.query::<(EntityId, &Transform)>();
    let found = query.iter_in(EntityBlock::of(entities[130]));
    let found: Vec<_> = found.map(|(entity, _)| entity).collect();
    assert_eq!(found, entities[128..192]);
    let last = query.iter_in(EntityBlock::of(entities[199]));
    assert_eq!(last.count(), 8);
}

#[test]
fn a_child_follows_a_parent_that_comes_later() {
    let mut world = World::new(1);
    let child = spawn_places(&mut world, 100)[99];
    let id = Uuid::from_name("late");
    let parent = Some(EntityRef::to(id));
    world.insert(child, ChildOf { parent });
    world.sync_transforms();
    let x = |world: &World| world.expect::<GlobalTransform>(child).position.x;
    assert_eq!(x(&world), 99.0);
    let parent = world.spawn_with_uuid("", id).unwrap();
    world.insert(parent, Transform::at(10.0, 0.0, 0.0));
    world.sync_transforms();
    assert_eq!(x(&world), 109.0);
}

/// Where everything is, and whether it is shown.
fn places(world: &World) -> Vec<(EntityId, GlobalTransform, bool)> {
    let query = world.query::<(EntityId, &GlobalTransform, &GlobalVisibility)>();
    let place = |(entity, global, shown): (_, &GlobalTransform, &GlobalVisibility)| {
        (entity, global.clone(), shown.visible)
    };
    query.iter().map(place).collect()
}

#[test]
fn following_changes_places_everything_like_starting_anew() {
    let mut world = World::new(1);
    let mut entities = spawn_places(&mut world, 300);
    let mut random = RandomStream::new(7);
    let mut pick = |count: usize| random.next_u64() as usize % count;
    for round in 0..400 {
        for _ in 0..=pick(4) {
            let entity = entities[pick(entities.len())];
            match pick(6) {
                0 | 1 => {
                    let x = pick(100) as f64;
                    let mut place = world.get_mut::<Transform>(entity).unwrap();
                    place.edit(|place| place.position.x = x);
                }
                2 => {
                    let value = if pick(2) == 0 {
                        VisibilityMode::Hidden
                    } else {
                        VisibilityMode::Inherited
                    };
                    world.insert(entity, Visibility { value });
                }
                3 => {
                    let parent = entities[pick(entities.len())];
                    let id = world.entities().uuid(parent).unwrap();
                    if world.check_parent(entity, id).is_ok() {
                        attach(&mut world, entity, parent);
                    }
                }
                4 => world.remove::<ChildOf>(entity),
                _ => {
                    world.despawn(entity);
                    entities.retain(|&entity| world.entities().is_alive(entity));
                    entities.extend(spawn_places(&mut world, 1));
                }
            }
        }
        world.sync_transforms();
        let followed = places(&world);
        // Forgets what the last sync knew.
        let entity = entities[0];
        world
            .restore_engine_state_json(entity, &parse("{}"))
            .unwrap();
        world.sync_transforms();
        assert!(followed == places(&world), "round {round}");
    }
}
