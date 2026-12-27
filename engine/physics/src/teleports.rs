//! Places and velocities that games set for what physics moves.

use std::collections::BTreeMap;

use log::warn;
use plana_core::math::{Vec3, normalize_or_identity};
use plana_world::SystemParam;
use plana_world::components::Transform;
use plana_world::entity::EntityId;
use plana_world::query::Query;
use plana_world::world::params::{Steering, Taker};
use plana_world::world::{Entities, World};

use crate::bodies::{Simulation, stop_along_locked_axes};
use crate::character::{CharacterController, CharacterExternalControl};
use crate::components::{BodyMotionKind, Collider, PhysicsKey, RigidBody, RigidBodyRuntime};
use crate::convert::vector;
use crate::ragdoll::RagdollRuntime;
use crate::requests::{SetBodyVelocityRequest, TeleportRequest};

#[derive(SystemParam)]
#[system_param(key = PhysicsKey)]
pub(crate) struct PlaceRequests<'w> {
    pub teleports: Taker<'w, TeleportRequest>,
    pub velocities: Taker<'w, SetBodyVelocityRequest>,
}

/// Whether physics writes the Transform of the entity.
fn is_moved_by_physics(
    character: Option<&CharacterController>,
    is_held: bool,
    ragdoll: Option<&RagdollRuntime>,
    body: Option<&RigidBody>,
    collider: Option<&Collider>,
) -> bool {
    let is_dynamic = |body: &RigidBody| body.enabled && body.motion_kind == BodyMotionKind::Dynamic;
    character.is_some_and(|character| character.enabled && !is_held)
        || ragdoll.is_some_and(RagdollRuntime::is_physics_active)
        || (body.is_some_and(is_dynamic) && collider.is_some_and(|collider| collider.enabled))
}

/// Whether physics writes the Transform of the entity, so that others have to send a `TeleportRequest`.
pub fn transform_moved_by_physics(world: &World, entity: EntityId) -> bool {
    !world.is_steered_elsewhere(entity)
        && is_moved_by_physics(
            world.get(entity),
            world.has::<CharacterExternalControl>(entity),
            world.get(entity),
            world.get(entity),
            world.get(entity),
        )
}

/// After an edit of the Transform, such as in the Editor: makes it a jump and not a movement.
pub fn teleport_to_edited_transform(world: &mut World, entity: EntityId) {
    let Some(transform) = world.get::<Transform>(entity).cloned() else {
        return;
    };
    if transform_moved_by_physics(world, entity) {
        let target = world.entities().make_ref(entity);
        world.send_request(TeleportRequest {
            target,
            position: transform.position,
            rotation: transform.rotation,
        });
    } else if let Some(mut edited) = world.get_mut::<Transform>(entity) {
        edited.edit(Transform::mark_teleported);
    }
}

/// What the requests read of the entities they name.
#[derive(Clone, Copy)]
pub(crate) struct Movables<'a, 'w> {
    pub entities: &'a Entities,
    pub steering: &'a Steering<'w>,
    pub characters: &'a Query<'w, (EntityId, &'static CharacterController)>,
    pub held: &'a Query<'w, &'static CharacterExternalControl>,
    pub ragdolls: &'a Query<'w, &'static mut RagdollRuntime>,
    pub bodies: &'a Query<'w, (&'static RigidBody, &'static Collider)>,
}

impl Movables<'_, '_> {
    fn is_moved(&self, entity: EntityId) -> bool {
        let (body, collider) = self.bodies.get(entity).unzip();
        is_moved_by_physics(
            self.characters.get(entity).map(|(_, character)| character),
            self.held.contains(entity),
            self.ragdolls.get(entity),
            body,
            collider,
        )
    }
}

impl Simulation {
    pub(crate) fn teleport(
        &mut self,
        requests: Vec<TeleportRequest>,
        world: &Movables,
        transforms: &mut Query<&'static mut Transform>,
        runtimes: &mut Query<&'static mut RigidBodyRuntime>,
    ) {
        // Several for one entity: the last one counts.
        let last: BTreeMap<EntityId, TeleportRequest> = (requests.into_iter())
            .filter_map(|request| Some((world.entities.resolve(&request.target)?, request)))
            .collect();
        for (entity, request) in last {
            let is_elsewhere = world.steering.is_elsewhere(entity);
            if is_elsewhere && !world.entities.is_host() {
                continue; // the host sends the place
            }
            let falls = (world.ragdolls.get(entity)).is_some_and(RagdollRuntime::is_physics_active);
            if !is_elsewhere && (falls || !world.is_moved(entity)) {
                warn!(
                    "TeleportRequest: entity {entity:?} is not a dynamic body or a character physics moves (an active \
                     ragdoll cannot be teleported); whoever moves it writes its Transform and marks it as teleported"
                );
                continue;
            }
            let rotation = normalize_or_identity(request.rotation);
            self.teleport_character(entity, request.position, rotation);
            if self.bodies.contains_key(&entity) {
                self.place(entity, request.position, rotation);
                self.set_velocity(entity, Some(Vec3::ZERO), Some(Vec3::ZERO));
                if let Some(runtime) = runtimes.get_mut(entity) {
                    *runtime = RigidBodyRuntime {
                        had_body: true,
                        ..RigidBodyRuntime::default()
                    };
                }
            }
            if let Some(mut transform) = transforms.get_mut(entity) {
                transform.edit(|transform| {
                    transform.position = request.position;
                    transform.rotation = rotation;
                    transform.mark_teleported();
                });
            }
        }
    }

    pub(crate) fn set_velocities(
        &mut self,
        requests: Vec<SetBodyVelocityRequest>,
        world: &Movables,
        runtimes: &mut Query<&'static mut RigidBodyRuntime>,
    ) {
        for request in requests {
            let Some(entity) = world.entities.resolve(&request.target) else {
                continue;
            };
            if world.steering.is_elsewhere(entity) {
                continue;
            }
            let body = self.bodies.get(&entity);
            if body.is_none_or(|body| body.motion() != BodyMotionKind::Dynamic) {
                warn!(
                    "SetBodyVelocityRequest: entity {entity:?} has no dynamic rigid body (a kinematic body's velocity \
                     comes from how it moves; a character's from its CharacterController)"
                );
                continue;
            }
            let (linear, angular) = (
                request.linear_velocity_mps,
                request.angular_velocity_rad_per_sec,
            );
            self.set_velocity(entity, linear, angular);
            if let Some(runtime) = runtimes.get_mut(entity) {
                runtime.linear_velocity_mps = linear.unwrap_or(runtime.linear_velocity_mps);
                runtime.angular_velocity_rad_per_sec =
                    angular.unwrap_or(runtime.angular_velocity_rad_per_sec);
            }
        }
    }

    fn set_velocity(&mut self, entity: EntityId, linear: Option<Vec3>, angular: Option<Vec3>) {
        let body = self.bodies.get(&entity).map(|body| body.handle);
        let Some(body) = body.and_then(|body| self.rapier.bodies.get_mut(body)) else {
            return;
        };
        if let Some(linear) = linear {
            body.set_linvel(vector(linear), true);
        }
        if let Some(angular) = angular {
            body.set_angvel(vector(angular), true);
        }
        stop_along_locked_axes(body);
    }
}
