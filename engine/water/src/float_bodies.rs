//! Lets bodies and ragdolls that are in water float.

use plana_core::math::WorldPosition;
use plana_physics::components::{BodyMotionKind, RigidBody};
use plana_physics::ragdoll::RagdollRuntime;
use plana_physics::requests::BodyBuoyancyRequest;
use plana_world::components::GlobalTransform;
use plana_world::entity::EntityId;
use plana_world::query::Query;
use plana_world::world::Entities;
use plana_world::world::params::Sender;

use crate::water_at::Waters;

pub(crate) fn float_bodies(
    entities: &Entities,
    waters: Waters,
    bodies: Query<(EntityId, &RigidBody, &GlobalTransform)>,
    ragdolls: Query<(EntityId, &RagdollRuntime, &GlobalTransform)>,
    mut buoyancy: Sender<BodyBuoyancyRequest>,
) {
    let mut float = |entity: EntityId, position: WorldPosition| {
        if let Some(water) = waters.find(position) {
            buoyancy.send(BodyBuoyancyRequest {
                target: entities.make_ref(entity),
                water_surface: water.surface,
                water_normal: water.normal,
                water_velocity_mps: water.velocity_mps,
                water_has_waves: water.has_waves,
            });
        }
    };
    for (entity, body, place) in &bodies {
        if body.motion_kind == BodyMotionKind::Dynamic {
            float(entity, place.position);
        }
    }
    for (entity, ragdoll, place) in &ragdolls {
        if ragdoll.is_physics_active() {
            float(entity, place.position);
        }
    }
}
