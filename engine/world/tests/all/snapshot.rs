use std::cell::Cell;
use std::panic::{AssertUnwindSafe, catch_unwind};

use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reflect::FieldFilter;
use plana_world::components::{ParticleBurstRequest, RuntimeKey, Transform, Visibility};
use plana_world::pool::Open;
use plana_world::query::Query;
use plana_world::world::{Service, TuningOwner, World};
use plana_world::{Component, Reflect, Resource};

use crate::{Mover, id_of};

#[derive(Clone, Debug, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
struct Score {
    points: u32,
    log: Vec<String>,
}

#[derive(Clone, Resource)]
#[allow(dead_code)]
struct Later(u32);
#[derive(Clone, Resource)]
#[allow(dead_code)]
struct Earlier(u32);

/// Stands for files that were read and what was made from the world.
struct Cache {
    files_read: u32,
    made_from_world: Option<u32>,
}
impl Service for Cache {
    const SERVICE_NAME: &'static str = "Cache";
    type Key = Open;
    fn after_restore(&mut self) {
        self.made_from_world = None;
    }
}

#[derive(Clone, Debug, Reflect, Resource)]
#[resource(tuning = "draw")]
struct DrawParams {
    cameras: bool,
}

fn describe(world: &World) -> Vec<(Json, u32, u32)> {
    let entities = world.entities().all().into_iter();
    entities
        .map(|e| {
            (
                world.entity_to_json(e, FieldFilter::All),
                e.index,
                e.generation.get(),
            )
        })
        .collect()
}

#[test]
fn it_puts_back_entities_components_resources_and_requests() {
    let mut world = World::new(1);
    world.register_game_resource::<Score>();
    let kept = world.spawn("Kept");
    world.insert(kept, Transform::at(1.0, 2.0, 3.0));
    let gone = world.spawn("Gone");
    world.insert(gone, Transform::default());
    let freed = world.spawn("Freed");
    world.despawn(freed);
    *world.resource_mut::<Score>().unwrap() = Score {
        points: 7,
        log: vec!["start".to_owned()],
    };
    world.send_request(ParticleBurstRequest::default());
    world.set_resource(Earlier(5));
    let before = describe(&world);
    let saved = world.capture_snapshot().unwrap();

    let first = world.spawn("Spawned");
    let first_uuid = id_of(&world, first);
    world.insert(first, Transform::default());
    world.despawn(gone);
    world.insert(kept, Transform::at(9.0, 9.0, 9.0));
    world.insert(kept, Visibility::default());
    world.resource_mut::<Score>().unwrap().points = 99;
    world
        .resource_mut::<Score>()
        .unwrap()
        .log
        .push("hit".to_owned());
    world.set_resource(Later(3));
    world.remove_resource::<Earlier>();
    assert_eq!(world.take_requests::<ParticleBurstRequest>().len(), 1);

    world.restore_snapshot(&saved).unwrap();
    assert_eq!(describe(&world), before);
    assert!(world.entities().is_alive(gone) && !world.entities().is_alive(first));
    let score = world.resource::<Score>().unwrap();
    assert_eq!(
        (score.points, &score.log[..]),
        (7, &["start".to_owned()][..])
    );
    assert!(world.resource::<Later>().is_none());
    assert_eq!(world.resource::<Earlier>().unwrap().0, 5);
    assert_eq!(world.take_requests::<ParticleBurstRequest>().len(), 1);

    let again = world.spawn("Spawned");
    assert_eq!((again, id_of(&world, again)), (first, first_uuid));
    world.restore_snapshot(&saved).unwrap();
    assert_eq!(describe(&world), before);
}

#[test]
fn a_service_is_not_in_it_and_drops_what_it_made_from_the_world() {
    let mut world = World::new(1);
    let saved = world.capture_snapshot().unwrap();
    world.set_service(Cache {
        files_read: 3,
        made_from_world: Some(1),
    });
    world.restore_snapshot(&saved).unwrap();
    let cache = world.service::<Cache>().unwrap();
    assert_eq!((cache.files_read, cache.made_from_world), (3, None));
}

#[test]
fn it_is_refused_across_a_registration_or_with_commands_waiting() {
    let mut world = World::new(1);
    world.register_component::<Mover>();
    let entity = world.spawn("Entity");
    world.commands().despawn(entity);
    assert!(world.capture_snapshot().is_err());
    world.apply_commands();
    let saved = world.capture_snapshot().unwrap();
    assert!(World::new(1).restore_snapshot(&saved).is_err());
}

#[test]
fn it_tells_the_readers_of_a_tuning_only_when_the_values_changed() {
    let mut world = World::new(1);
    world.register_tuning::<DrawParams>(TuningOwner::Engine);
    let revision = |world: &World| world.tuning_revision::<DrawParams>();
    world
        .patch_tuning("draw", &json_object! { "cameras": true })
        .unwrap();
    let saved = world.capture_snapshot().unwrap();
    let kept = revision(&world);
    world.restore_snapshot(&saved).unwrap();
    assert_eq!(revision(&world), kept);
    world
        .patch_tuning("draw", &json_object! { "cameras": false })
        .unwrap();
    let edited = revision(&world);
    world.restore_snapshot(&saved).unwrap();
    assert!(world.resource::<DrawParams>().unwrap().cameras && revision(&world) > edited);
}

#[allow(dead_code)]
fn the_key_of_a_service_can_be_a_module<T: Service<Key = RuntimeKey>>() {}

#[test]
fn a_field_of_a_game_resource_is_found_by_its_names() {
    let mut world = World::new(1);
    world.register_game_resource::<Score>();
    world.set_resource(Score {
        points: 7,
        log: vec!["first".to_owned(), "second".to_owned()],
    });
    let points = world.find_game_field("Score", "points").unwrap();
    assert_eq!(points.info().key, "points");
    assert_eq!(points.read(), Json::from(7));
    let log = world.find_game_field("Score", "log").unwrap();
    assert_eq!(log.element_count(), 2);
    assert_eq!(log.read_element(1), Json::from("second"));
    assert!(world.find_game_field("Score", "Points").is_none());
    assert!(world.find_game_field("Later", "points").is_none());
}

thread_local! {
    static CLONES_LEFT: Cell<u32> = const { Cell::new(u32::MAX) };
}

/// Its `clone` panics once `CLONES_LEFT` have been made.
#[derive(Debug, Reflect, Component)]
struct Fragile {
    number: u32,
}
impl Clone for Fragile {
    fn clone(&self) -> Self {
        CLONES_LEFT.set(CLONES_LEFT.get().checked_sub(1).expect("a clone is left"));
        Self {
            number: self.number,
        }
    }
}

#[test]
fn a_restore_that_panics_leaves_a_value_for_each_member() {
    let mut world = World::new(1);
    let entities = ["a", "b", "c"].map(|name| world.spawn(name));
    for (number, entity) in (1..).zip(entities) {
        world.insert(entity, Fragile { number });
    }
    let saved = world.capture_snapshot().unwrap();
    world.despawn(entities[1]);
    world.despawn(entities[2]);

    CLONES_LEFT.set(1);
    catch_unwind(AssertUnwindSafe(|| world.restore_snapshot(&saved))).unwrap_err();
    CLONES_LEFT.set(u32::MAX);

    let mut numbers = Vec::new();
    for fragile in &mut world.split::<Query<&mut Fragile>>() {
        numbers.push(fragile.number);
    }
    assert_eq!(numbers, [1]);
}

#[test]
fn snapshots_that_share_what_stayed_the_same_each_bring_back_their_own_time() {
    let mut world = World::new(1);
    world.register_component::<Mover>();
    let entities: Vec<_> = (0..300).map(|_| world.spawn("Box")).collect();
    for &entity in &entities {
        world.insert(entity, Transform::default());
        world.insert(entity, Mover::default());
    }
    let mut times = Vec::new();
    for step in 0..6 {
        let at = |place: usize| entities[(place + step * 70) % entities.len()];
        match step {
            0 => {}
            1 => world.insert(at(0), Transform::at(1.0, 2.0, 3.0)),
            2 => {
                world.remove::<Mover>(at(0));
                world.despawn(at(1));
            }
            3 => {
                let spawned = world.spawn("New");
                world.insert(spawned, Mover::default());
            }
            4 => {
                let (_, before): &(_, Vec<_>) = &times[1];
                world.restore_snapshot(&times[1].0).unwrap();
                assert_eq!(&describe(&world), before);
                world.insert(at(0), Transform::at(4.0, 5.0, 6.0));
            }
            _ => world.clear(),
        }
        times.push((world.capture_snapshot().unwrap(), describe(&world)));
    }
    for (saved, then) in times.iter().chain(times.iter().rev()) {
        world.restore_snapshot(saved).unwrap();
        assert_eq!(&describe(&world), then);
        let again = world.capture_snapshot().unwrap();
        world.restore_snapshot(&again).unwrap();
        assert_eq!(&describe(&world), then);
    }
}

#[test]
fn a_snapshot_has_what_changed_after_it_was_copied_ahead() {
    let mut world = World::new(1);
    let entities: Vec<_> = (0..200).map(|_| world.spawn("Crate")).collect();
    for &entity in &entities {
        world.insert(entity, Transform::default());
        world.insert(entity, Mover::default());
    }
    const PARTS: usize = 3;
    let copied: Vec<_> = (0..PARTS)
        .map(|part| world.copy_ahead(part, PARTS))
        .collect();
    world.insert(entities[0], Transform::at(1.0, 2.0, 3.0));
    world.remove::<Mover>(entities[70]);
    world.despawn(entities[140]);
    let before = describe(&world);
    let saved = world.capture_snapshot().unwrap();
    drop(copied);
    world.clear();
    world.restore_snapshot(&saved).unwrap();
    assert_eq!(describe(&world), before);
}

#[test]
fn what_was_parked_comes_back_the_same_from_a_file() {
    let mut world = World::new(7);
    let parent = world.spawn("Lamp post");
    let lamp = world.spawn("Lamp");
    let post = Transform {
        position: plana_core::math::WorldPosition::new(1_234.567_891_234, -0.1, 1e-7),
        ..Transform::default()
    };
    world.insert(parent, post);
    let link = world.entities().make_ref(parent);
    world.insert(
        lamp,
        plana_world::components::ChildOf { parent: Some(link) },
    );
    world.insert(lamp, Transform::default());
    world.insert(
        lamp,
        plana_world::components::PointLight {
            range_m: 0.1 + 0.2,
            ..Default::default()
        },
    );
    world.sync_transforms();
    let before = describe(&world);

    let parked = world.park(&[parent, lamp]);
    let files = world.parked_files();
    let entities = parked.with_uuids().to_vec();
    let read = std::thread::spawn(move || {
        let text = files.write(&parked);
        files.read(text.as_bytes(), entities).unwrap()
    });
    world.unpark(&read.join().unwrap());
    assert_eq!(describe(&world), before);
}
