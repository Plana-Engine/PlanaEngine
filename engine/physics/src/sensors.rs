//! What is inside the sensors after a step.

use plana_world::SystemParam;
use plana_world::entity::EntityId;
use plana_world::query::Query;
use plana_world::world::Entities;
use plana_world::world::params::MessageWriter;

use crate::components::{
    PhysicsKey, Sensor, SensorEnteredMessage, SensorExitedMessage, SensorRuntime,
};
use crate::physics_world::PhysicsWorld;
use crate::queries::Physics;

#[derive(SystemParam)]
#[system_param(key = PhysicsKey)]
pub(crate) struct Sensors<'w> {
    parts: Query<'w, (EntityId, &'static Sensor, &'static mut SensorRuntime)>,
    entered: MessageWriter<'w, SensorEnteredMessage>,
    exited: MessageWriter<'w, SensorExitedMessage>,
}

pub(crate) fn update_sensors(physics: &PhysicsWorld, entities: &Entities, mut world: Sensors) {
    for (entity, sensor, runtime) in &mut world.parts {
        let layers = if sensor.detect_layers.is_empty() {
            physics.layers().seen_by_sensors
        } else {
            physics.layer_mask(sensor.detect_layers.iter().copied())
        };
        let found = Physics::new(entities, physics).find_inside(entity, layers);
        let sensor = entities.make_ref(entity);
        for &other in &runtime.inside {
            if !(other.entity).is_some_and(|other| found.binary_search(&other).is_ok()) {
                world.exited.write(SensorExitedMessage { sensor, other });
            }
        }
        let inside: Vec<_> = found
            .into_iter()
            .map(|entity| entities.make_ref(entity))
            .collect();
        for &other in &inside {
            if !(runtime.inside.iter()).any(|before| before.entity == other.entity) {
                world.entered.write(SensorEnteredMessage { sensor, other });
            }
        }
        runtime.inside = inside;
    }
}
