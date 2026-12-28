use plana_core::math::Quat;
use plana_core::math::Vec3;
use plana_physics::components::{
    CollisionMessage, RigidBody, Sensor, SensorEnteredMessage, SensorExitedMessage, SensorRuntime,
};
use plana_physics::requests::TeleportRequest;
use plana_world::entity::{EntityId, EntityRef};

use crate::{Stage, assert_near, box_of, place};

#[derive(Default)]
struct Events {
    entered: Vec<EntityRef>,
    exited: Vec<EntityRef>,
    sensor_contacts: usize,
}

fn watch(stage: &mut Stage, sensor: EntityId, ticks: usize) -> Events {
    let mut events = Events::default();
    for _ in 0..ticks {
        stage.step(1);
        let entities = stage.world.entities();
        let is_sensor = |it: &EntityRef| entities.resolve(it) == Some(sensor);
        for entered in stage.world.messages::<SensorEnteredMessage>() {
            assert!(is_sensor(&entered.sensor));
            events.entered.push(entered.other);
        }
        for exited in stage.world.messages::<SensorExitedMessage>() {
            assert!(is_sensor(&exited.sensor));
            events.exited.push(exited.other);
        }
        let contacts = stage.world.messages::<CollisionMessage>().iter();
        events.sensor_contacts += contacts
            .filter(|contact| is_sensor(&contact.entity_a) || is_sensor(&contact.entity_b))
            .count();
    }
    events
}

fn inside_of(stage: &Stage, sensor: EntityId) -> Vec<EntityId> {
    let inside = &stage.world.expect::<SensorRuntime>(sensor).inside;
    inside.iter().filter_map(|other| other.entity).collect()
}

fn teleport(stage: &mut Stage, entity: EntityId, at: [f64; 3]) {
    let request = TeleportRequest {
        target: stage.world.entities().make_ref(entity),
        position: place(at),
        rotation: Quat::IDENTITY,
    };
    stage.world.send_request(request);
}

#[test]
fn a_sensor_reports_each_body_once_when_it_comes_in_and_once_when_it_leaves_or_is_gone() {
    let mut stage = Stage::new();
    stage.floor();
    let sensor = stage.spawn([0.0, 1.0, 0.0], box_of([2.0, 1.0, 2.0]));
    stage.world.insert(sensor, Sensor::default());
    let crates = [-1.0, 1.0]
        .map(|x| stage.spawn_body([x, 4.0, 0.0], box_of([0.3; 3]), RigidBody::default()));
    let refs = crates.map(|entity| stage.world.entities().make_ref(entity));

    let events = watch(&mut stage, sensor, 240);
    assert_eq!(events.entered, refs);
    assert_eq!(events.exited, []);
    assert_eq!(events.sensor_contacts, 0);
    assert_eq!(inside_of(&stage, sensor), crates);
    assert!(stage.position(crates[0]).y < 1.0);

    teleport(&mut stage, crates[1], [10.0, 0.3, 0.0]);
    let events = watch(&mut stage, sensor, 2);
    assert_eq!(events.entered, []);
    assert_eq!(events.exited, [refs[1]]);
    assert_eq!(inside_of(&stage, sensor), [crates[0]]);

    stage.world.despawn(crates[0]);
    let events = watch(&mut stage, sensor, 1);
    assert_eq!(events.exited, [refs[0]]);
    assert_eq!(stage.world.entities().resolve(&events.exited[0]), None);
    assert_eq!(inside_of(&stage, sensor), []);

    stage.world.remove::<Sensor>(sensor);
    teleport(&mut stage, crates[1], [0.0, 4.0, 0.0]);
    let events = watch(&mut stage, sensor, 120);
    assert_eq!(events.entered, []);
    assert!(stage.world.get::<SensorRuntime>(sensor).is_none());
    assert!(stage.position(crates[1]).y > 2.0);
}

#[test]
fn each_entity_of_a_contact_has_its_side_with_the_normal_away_from_it() {
    let mut stage = Stage::new();
    let floor = stage.floor();
    let falling = stage.spawn_body([0.0, 2.0, 0.0], box_of([0.5; 3]), RigidBody::default());
    let landing = (0..120).find_map(|_| {
        stage.step(1);
        stage.world.messages::<CollisionMessage>().first().cloned()
    });
    let mut sides = landing.unwrap().sides(stage.world.entities());
    sides.sort_by_key(|side| side.mine != Some(falling));
    let [mine, others] = sides;
    assert_eq!((mine.mine, mine.other), (Some(falling), Some(floor)));
    assert_eq!((others.mine, others.other), (Some(floor), Some(falling)));
    assert_near(mine.normal_to_other.y.into(), -1.0, 0.01);
    assert_eq!(others.normal_to_other, Vec3::ZERO - mine.normal_to_other);
}
