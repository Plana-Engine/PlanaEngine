use plana_core::error::{Error, ErrorCode, Result};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reflect::FieldFilter;
use plana_world::components::{ParticleBurstRequest, RuntimeKey, Transform, Visibility};
use plana_world::pool::Open;
use plana_world::world::{GameResource, Service, World};
use plana_world::{Reflect, resource, tuning};

use crate::{Mover, id_of};

#[derive(Clone, Debug, Reflect)]
struct Score {
    points: u32,
    log: Vec<String>,
}
resource!(Score, "Score");
impl GameResource for Score {}

#[derive(Clone)]
#[allow(dead_code)]
struct Later(u32);
resource!(Later, "Later");
#[derive(Clone)]
#[allow(dead_code)]
struct Earlier(u32);
resource!(Earlier, "Earlier");

/// Stands for a third-party library that keeps its own state.
struct Library {
    steps: u32,
    refuses: bool,
}
impl Service for Library {
    const SERVICE_NAME: &'static str = "Library";
    type Key = Open;
    type Saved = u32;
    fn capture(&self) -> Result<u32> {
        if self.refuses {
            Err(Error::new(ErrorCode::Refused, "test"))
        } else {
            Ok(self.steps)
        }
    }
    fn restore(&mut self, saved: &u32) -> Result<()> {
        self.steps = *saved;
        Ok(())
    }
}

#[derive(Clone, Debug, Reflect)]
struct DrawParams {
    cameras: bool,
}
tuning!(DrawParams, "draw");

fn describe(world: &World) -> Vec<(Json, u32, u32)> {
    let entities = world.entities().all().into_iter();
    entities
        .map(|e| {
            (
                world.entity_to_json(e, FieldFilter::All),
                e.index,
                e.generation,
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
fn it_holds_the_state_of_a_library() {
    let mut world = World::new(1);
    world.set_service(Library {
        steps: 3,
        refuses: false,
    });
    let saved = world.capture_snapshot().unwrap();
    world.service_mut::<Library>().unwrap().steps = 9;
    world.restore_snapshot(&saved).unwrap();
    assert_eq!(world.service::<Library>().unwrap().steps, 3);
    world.service_mut::<Library>().unwrap().refuses = true;
    assert!(world.capture_snapshot().is_err());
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
    world.register_tuning::<DrawParams>(false);
    let revision = |world: &World| world.tuning_revision::<DrawParams>();
    world
        .patch_tuning("draw", &json_object! { "Cameras": true })
        .unwrap();
    let saved = world.capture_snapshot().unwrap();
    let kept = revision(&world);
    world.restore_snapshot(&saved).unwrap();
    assert_eq!(revision(&world), kept);
    world
        .patch_tuning("draw", &json_object! { "Cameras": false })
        .unwrap();
    let edited = revision(&world);
    world.restore_snapshot(&saved).unwrap();
    assert!(world.resource::<DrawParams>().unwrap().cameras && revision(&world) > edited);
}

#[allow(dead_code)]
fn the_key_of_a_service_can_be_a_module<T: Service<Key = RuntimeKey>>() {}
