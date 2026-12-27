//! The systems: the world's Transforms into physics, the step, and back.

use std::collections::BTreeSet;

use log::warn;
use plana_core::math::{Quat, Vec3, WorldPosition, normalize_or_identity};
use plana_core::string_id::StringId;
use plana_world::SystemParam;
use plana_world::components::Transform;
use plana_world::entity::EntityId;
use plana_world::query::Query;
use plana_world::scheduler::Scheduler;
use plana_world::system::{SystemStage, WhilePaused};
use plana_world::time::FixedTime;
use plana_world::world::params::{MessageWriter, Res, SrvMut, Steering, Taker};
use plana_world::world::{Entities, TuningOwner, World};

use crate::bodies::{BodySettings, Simulation, WantedBody, groups_of, locks_everything};
use crate::character::{
    CharacterController, CharacterControllerRuntime, CharacterExternalControl, CharacterMoveInput,
};
use crate::character_step::{Characters, controller_moves};
use crate::components::{
    BodyMotionKind, Collider, CollisionMessage, LockedAxes, PHYSICS_WRITE, PhysicsKey, RigidBody,
    RigidBodyRuntime, Sensor, SensorEnteredMessage, SensorExitedMessage, SensorRuntime,
};
use crate::convert::{position_of, quat_of};
use crate::draw::debug_draw;
use crate::layers::{DEFAULT_LAYER, Layers, PhysicsLayersParams};
use crate::physics_world::PhysicsWorld;
use crate::ragdoll::{Ragdoll, RagdollRuntime};
use crate::ragdoll_step::RagdollBodies;
use crate::requests::{
    BodyBuoyancyRequest, BodyImpulseRequest, CharacterAnimationTurnRequest, CharacterJumpRequest,
    CharacterLaunchRequest, CharacterRootMotionRequest, RagdollActivateRequest,
    RagdollRecoverRequest, SetBodyVelocityRequest, TeleportRequest,
};
use crate::sensors::{Sensors, update_sensors};
use crate::surface::SurfaceMaterialsParams;
use crate::teleports::{Movables, PlaceRequests};

pub(crate) fn register(world: &mut World) {
    world.register::<RigidBody>();
    world.register::<RigidBodyRuntime>();
    world.register::<LockedAxes>();
    world.register::<Collider>();
    world.register::<Sensor>();
    world.register::<SensorRuntime>();
    world.register::<CharacterController>();
    world.register::<CharacterMoveInput>();
    world.register::<CharacterExternalControl>();
    world.register::<CharacterControllerRuntime>();
    world.register::<Ragdoll>();
    world.register::<RagdollRuntime>();
    world.register_tuning::<SurfaceMaterialsParams>(TuningOwner::Engine);
    world.register_tuning::<PhysicsLayersParams>(TuningOwner::Engine);
    world.register_request::<CharacterJumpRequest>();
    world.register_request::<CharacterLaunchRequest>();
    world.register_request::<CharacterRootMotionRequest>();
    world.register_request::<CharacterAnimationTurnRequest>();
    world.register_request::<RagdollActivateRequest>();
    world.register_request::<RagdollRecoverRequest>();
    world.register_request::<BodyImpulseRequest>();
    world.register_request::<BodyBuoyancyRequest>();
    world.register_request::<TeleportRequest>();
    world.register_request::<SetBodyVelocityRequest>();
    world.register_message::<CollisionMessage>();
    world.register_message::<SensorEnteredMessage>();
    world.register_message::<SensorExitedMessage>();
}

pub(crate) fn add(scheduler: &mut Scheduler) {
    let stage = SystemStage::Physics;
    scheduler
        .add_with(&PHYSICS_WRITE, stage, sync_from_world)
        .named("physics.sync_from_world")
        .in_pause(WhilePaused::RunsInAnyPause);
    scheduler
        .add_with(&PHYSICS_WRITE, stage, step)
        .named("physics.step")
        .after("physics.sync_from_world");
    scheduler
        .add_with(&PHYSICS_WRITE, stage, sync_to_world)
        .named("physics.sync_to_world")
        .after("physics.step")
        .in_pause(WhilePaused::RunsInAnyPause);
    scheduler
        .add(SystemStage::Extract, debug_draw)
        .named("physics.debug_draw");
}

type ColliderParts = (
    EntityId,
    &'static Collider,
    Option<&'static RigidBody>,
    Option<&'static LockedAxes>,
    Option<&'static Sensor>,
);

#[derive(SystemParam)]
#[system_param(key = PhysicsKey)]
struct BodySource<'w> {
    entities: &'w Entities,
    steering: Steering<'w>,
    surfaces: Res<'w, SurfaceMaterialsParams>,
    layers: Res<'w, PhysicsLayersParams>,
    colliders: Query<'w, ColliderParts>,
    runtimes: Query<'w, &'static mut RigidBodyRuntime>,
    transforms: Query<'w, &'static mut Transform>,
    bodies: Query<'w, (&'static RigidBody, &'static Collider)>,
}

#[derive(SystemParam)]
#[system_param(key = PhysicsKey)]
struct CharacterSource<'w> {
    controllers: Query<'w, (EntityId, &'static CharacterController)>,
    held: Query<'w, &'static CharacterExternalControl>,
    runtimes: Query<'w, &'static mut CharacterControllerRuntime>,
    ragdolls: Query<'w, (EntityId, &'static Ragdoll)>,
    ragdoll_runtimes: Query<'w, &'static mut RagdollRuntime>,
}

fn sync_from_world<'w>(
    mut physics: SrvMut<PhysicsWorld>,
    time: Res<FixedTime>,
    source: BodySource<'w>,
    mut characters: CharacterSource<'w>,
    mut requests: PlaceRequests,
    mut recovers: Taker<RagdollRecoverRequest>,
) {
    let BodySource {
        entities,
        steering,
        surfaces,
        layers,
        colliders,
        mut runtimes,
        mut transforms,
        bodies,
    } = source;
    physics.follow_layers(&layers);
    let mut fallen = RagdollBodies {
        transforms: &mut transforms,
        ragdolls: &mut characters.ragdoll_runtimes,
        characters: &mut characters.runtimes,
    };
    physics.simulation.announce_ragdolls(&mut fallen);
    if time.delta_sec > 0.0 {
        let asked = recovers.take().into_iter();
        let asked = asked.filter_map(|recover| entities.resolve(&recover.target));
        physics.recover_ragdolls(asked.collect(), entities, &mut fallen);
    }
    let (simulation, layers, mut shapes) = physics.parts();
    let ragdolls = &characters.ragdolls;
    simulation.sync_ragdolls(entities, ragdolls, &mut fallen, time.delta_sec);
    sync_characters(simulation, layers, entities, &characters, &transforms);

    let stale: Vec<EntityId> = (simulation.bodies.keys().copied())
        .filter(|entity| {
            let parts = colliders
                .get(*entity)
                .filter(|_| entities.is_alive(*entity));
            !transforms.contains(*entity)
                || simulation.characters.contains_key(entity)
                || !parts.is_some_and(|(_, collider, body, ..)| {
                    collider.enabled && body.is_none_or(|body| body.enabled)
                })
        })
        .collect();
    for entity in stale {
        simulation.remove_body(entity, runtimes.get_mut(entity));
    }
    for (entity, collider, body, locked, sensor) in &colliders {
        let is_enabled = collider.enabled
            && body.is_none_or(|body| body.enabled)
            && !simulation.characters.contains_key(&entity);
        let Some(transform) = transforms.get(entity).filter(|_| is_enabled) else {
            continue;
        };
        let is_steered_elsewhere = steering.is_elsewhere(entity);
        let wanted = read_wanted(
            (collider, body, locked, sensor.is_some()),
            layers,
            &surfaces,
            is_steered_elsewhere,
        );
        if simulation.can_become(entity, &wanted) {
            simulation.update_body(
                entity,
                transform,
                collider,
                wanted,
                &mut shapes,
                time.delta_sec,
            );
        } else {
            simulation.remove_body(entity, runtimes.get_mut(entity));
            let runtime = runtimes.get_mut(entity);
            simulation.add_body(entity, transform, collider, wanted, runtime, &mut shapes);
        }
    }

    let movables = Movables {
        entities,
        steering: &steering,
        characters: &characters.controllers,
        held: &characters.held,
        ragdolls: &characters.ragdoll_runtimes,
        bodies: &bodies,
    };
    let teleports = requests.teleports.take();
    simulation.teleport(teleports, &movables, &mut transforms, &mut runtimes);
    if time.delta_sec > 0.0 {
        let velocities = requests.velocities.take();
        simulation.set_velocities(velocities, &movables, &mut runtimes);
    }
}

fn sync_characters(
    simulation: &mut Simulation,
    layers: &Layers,
    entities: &Entities,
    source: &CharacterSource,
    transforms: &Query<&'static mut Transform>,
) {
    let wanted = |entity: EntityId| {
        let (_, controller) = source.controllers.get(entity)?;
        let transform = transforms.get(entity)?;
        (controller.enabled && entities.is_alive(entity)).then_some((controller, transform))
    };
    let stale: Vec<EntityId> = (simulation.characters.keys().copied())
        .filter(|entity| wanted(*entity).is_none())
        .collect();
    for entity in stale {
        simulation.remove_character(entity);
    }
    for (entity, _) in &source.controllers {
        let (Some((controller, transform)), Some(runtime)) =
            (wanted(entity), source.runtimes.get(entity))
        else {
            continue;
        };
        if let Some(character) = simulation.characters.get(&entity) {
            if character.controller != *controller {
                simulation.edit_character(entity, |character| {
                    character.controller = controller.clone();
                });
            }
            continue;
        }
        let place = (
            transform.position,
            normalize_or_identity(transform.rotation),
        );
        let motion = (runtime.velocity_mps, runtime.using_crouch_shape);
        simulation.add_character(entity, controller, layers, place, motion);
        if !controller_moves(source.held.contains(entity), runtime) {
            simulation.edit_character(entity, |character| {
                character.is_present = false;
                character.velocity_mps = Vec3::ZERO;
            });
        }
    }
}

fn read_wanted(
    (collider, body, locked, is_sensor): (&Collider, Option<&RigidBody>, Option<&LockedAxes>, bool),
    layers: &Layers,
    surfaces: &SurfaceMaterialsParams,
    is_steered_elsewhere: bool,
) -> WantedBody {
    let surface = surfaces.of(collider.surface);
    let own = |value: f32, of_surface: f32| if value >= 0.0 { value } else { of_surface };
    let mut body = body.cloned().unwrap_or(RigidBody {
        motion_kind: BodyMotionKind::Static,
        ..RigidBody::default()
    });
    let locked = locked.cloned().unwrap_or_default();
    if locks_everything(&locked) {
        body.motion_kind = BodyMotionKind::Static;
    } else if body.motion_kind == BodyMotionKind::Dynamic && is_steered_elsewhere {
        body.motion_kind = BodyMotionKind::Kinematic;
    }
    let layer = if collider.layer.is_empty() {
        StringId::new(DEFAULT_LAYER)
    } else {
        collider.layer
    };
    WantedBody {
        settings: BodySettings {
            body,
            locked,
            friction: own(collider.override_friction, surface.friction),
            restitution: own(collider.override_restitution, surface.restitution),
        },
        layer,
        groups: groups_of(layers, layers.index_of(layer), is_sensor),
        is_sensor,
    }
}

#[derive(SystemParam)]
#[system_param(key = PhysicsKey)]
struct Pushes<'w> {
    impulses: Taker<'w, BodyImpulseRequest>,
    waters: Taker<'w, BodyBuoyancyRequest>,
}

fn step(
    mut physics: SrvMut<PhysicsWorld>,
    time: Res<FixedTime>,
    entities: &Entities,
    mut pushes: Pushes,
    mut contacts: MessageWriter<CollisionMessage>,
    characters: Characters,
    sensors: Sensors,
) {
    if time.delta_sec <= 0.0 {
        return;
    }
    for impulse in pushes.impulses.take() {
        if let Some(entity) = entities.resolve(&impulse.target) {
            physics.add_impulse(entity, impulse.impulse_ns);
        }
    }
    let mut floated = Vec::new();
    for water in pushes.waters.take() {
        if let Some(entity) = entities.resolve(&water.target) {
            floated.extend(physics.simulation.float(entity, &water, time.delta_sec));
        }
    }
    for contact in physics.advance(time.delta_sec, entities) {
        contacts.write(contact.clone());
    }
    physics.simulation.end_floating(&floated);
    physics.step_characters(entities, characters, time.delta_sec);
    update_sensors(&physics, entities, sensors);
}

/// `place` is what physics wrote last.
pub(crate) fn warn_if_moved_by_others(
    warned: &mut BTreeSet<EntityId>,
    entity: EntityId,
    current: &Transform,
    (position, rotation): (WorldPosition, Quat),
) {
    // The physics' rotation is normalized, the current one may not be.
    const SAME_ROTATION_COS: f32 = 0.999_999;
    let cos = normalize_or_identity(current.rotation).dot(rotation).abs();
    let is_same = current.position == position && cos >= SAME_ROTATION_COS;
    if !is_same && warned.insert(entity) {
        warn!(
            "Something wrote the Transform of entity {entity:?}, which physics moves and so writes over; send a \
             TeleportRequest to place it"
        );
    }
}

#[derive(SystemParam)]
#[system_param(key = PhysicsKey)]
struct MovedParts<'w> {
    transforms: Query<'w, &'static mut Transform>,
    bodies: Query<'w, &'static mut RigidBodyRuntime>,
    characters: Query<'w, &'static mut CharacterControllerRuntime>,
    ragdolls: Query<'w, &'static Ragdoll>,
    ragdoll_runtimes: Query<'w, &'static mut RagdollRuntime>,
}

fn sync_to_world(
    mut physics: SrvMut<PhysicsWorld>,
    time: Res<FixedTime>,
    entities: &Entities,
    steering: Steering,
    held: Query<&CharacterExternalControl>,
    moved: MovedParts,
) {
    let MovedParts {
        mut transforms,
        bodies: mut runtimes,
        mut characters,
        ragdolls,
        mut ragdoll_runtimes,
    } = moved;
    let fallen = RagdollBodies {
        transforms: &mut transforms,
        ragdolls: &mut ragdoll_runtimes,
        characters: &mut characters,
    };
    physics.follow_ragdolls(entities, &ragdolls, fallen, time.delta_sec);
    let PhysicsWorld {
        simulation,
        warned_moved_by_others,
        ..
    } = &mut *physics;
    for (&entity, character) in &simulation.characters {
        let runtime = characters.get(entity);
        let is_moved = runtime.is_none_or(|it| controller_moves(held.contains(entity), it));
        if !entities.is_alive(entity) || !is_moved || steering.is_elsewhere(entity) {
            continue;
        }
        if let Some(mut transform) = transforms.get_mut(entity) {
            transform.edit(|transform| {
                (transform.position, transform.rotation) = (character.position, character.rotation);
            });
        }
    }
    for (&entity, body) in &mut simulation.bodies {
        if body.motion() == BodyMotionKind::Static || !entities.is_alive(entity) {
            continue;
        }
        let moved = &simulation.rapier.bodies[body.handle];
        if body.motion() == BodyMotionKind::Dynamic {
            let place = (position_of(moved.translation()), quat_of(moved.rotation()));
            if let Some(mut transform) = transforms.get_mut(entity) {
                warn_if_moved_by_others(
                    warned_moved_by_others,
                    entity,
                    &transform,
                    (body.position, body.rotation),
                );
                transform.edit(|transform| (transform.position, transform.rotation) = place);
            }
            (body.position, body.rotation) = place;
        }
        if let Some(runtime) = runtimes.get_mut(entity) {
            runtime.linear_velocity_mps = moved.linvel().as_vec3();
            runtime.angular_velocity_rad_per_sec = moved.angvel().as_vec3();
        }
    }
}
