//! The systems: the world's Transforms into physics, the step, and back.

use std::collections::BTreeSet;
use std::sync::Arc;

use log::warn;
use plana_core::math::{Quat, Vec3, WorldPosition};
use plana_core::sections;
use plana_core::string_id::StringId;
use plana_world::SystemParam;
use plana_world::changes::EntityBlock;
use plana_world::components::{Mesh, Transform};
use plana_world::entity::EntityId;
use plana_world::query::Query;
use plana_world::scheduler::Scheduler;
use plana_world::system::{SystemStage, WhilePaused};
use plana_world::time::FixedTime;
use plana_world::world::params::{MessageWriter, Res, ResMut, Steering, Taker};
use plana_world::world::{Entities, TuningOwner, World};

use crate::bodies::{BodySettings, Simulation, WantedBody, groups_of, locks_everything};
use crate::breakable::{BreakRequest, Breakable, BreakableRuntime, BrokenMessage};
use crate::breakable_step::{BreakableParts, Breaks};
use crate::character::{
    CharacterExternalControl, CharacterMoveInput, CharacterMovement, CharacterMovementRuntime,
    CharacterMovementState,
};
use crate::character_step::{Characters, physics_moves};
use crate::components::{
    BodyMotionKind, Collider, CollisionMessage, LockedAxes, PHYSICS_WRITE, PhysicsKey, RigidBody,
    RigidBodyRuntime, Sensor, SensorEnteredMessage, SensorExitedMessage, SensorRuntime,
};
use crate::convert::{position_of, quat_of};
pub use crate::draw::debug_draw;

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
use crate::tag::Tag;
use crate::teleports::{Movables, PlaceRequests};
use crate::walker::Presence;

pub(crate) fn register(world: &mut World) {
    world.register::<RigidBody>();
    world.register::<RigidBodyRuntime>();
    world.register::<LockedAxes>();
    world.register::<Collider>();
    world.register::<Breakable>();
    world.register::<BreakableRuntime>();
    world.register::<Sensor>();
    world.register::<SensorRuntime>();
    world.register::<CharacterMovement>();
    world.register::<CharacterMoveInput>();
    world.register::<CharacterExternalControl>();
    world.register::<CharacterMovementRuntime>();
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
    world.register_request::<BreakRequest>();
    world.register_request::<BodyBuoyancyRequest>();
    world.register_request::<TeleportRequest>();
    world.register_request::<SetBodyVelocityRequest>();
    world.register_message::<CollisionMessage>();
    world.register_message::<BrokenMessage>();
    world.register_message::<SensorEnteredMessage>();
    world.register_message::<SensorExitedMessage>();
}

pub(crate) fn add(scheduler: &mut Scheduler) {
    let stage = SystemStage::Physics;
    scheduler
        .add_with(&PHYSICS_WRITE, stage, sync_from_world)
        .in_pause(WhilePaused::RunsInAnyPause);
    scheduler
        .add_with(&PHYSICS_WRITE, stage, step)
        .after(sync_from_world);
    scheduler
        .add_with(&PHYSICS_WRITE, stage, sync_to_world)
        .after(step)
        .in_pause(WhilePaused::RunsInAnyPause);
    scheduler.add(SystemStage::Extract, debug_draw);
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
    surfaces: Res<'w, SurfaceMaterialsParams>,
    layers: Res<'w, PhysicsLayersParams>,
    colliders: Query<'w, ColliderParts>,
    runtimes: Query<'w, &'static mut RigidBodyRuntime>,
    transforms: Query<'w, &'static mut Transform>,
    bodies: Query<'w, (&'static RigidBody, &'static Collider)>,
    breakables: Query<'w, (EntityId, &'static Mesh, &'static BreakableRuntime)>,
    broken: MessageWriter<'w, BrokenMessage>,
}

#[derive(SystemParam)]
#[system_param(key = PhysicsKey)]
struct CharacterSource<'w> {
    steering: Steering<'w>,
    movements: Query<'w, (EntityId, &'static CharacterMovement)>,
    held: Query<'w, &'static CharacterExternalControl>,
    runtimes: Query<'w, &'static mut CharacterMovementRuntime>,
    ragdolls: Query<'w, (EntityId, &'static Ragdoll)>,
    ragdoll_runtimes: Query<'w, &'static mut RagdollRuntime>,
}

impl PhysicsWorld {
    fn warn_of_second_shapes(&mut self, characters: Vec<EntityId>) {
        for entity in characters {
            if self.warned_second_shapes.insert(entity) {
                warn!(
                    "The Collider of entity {entity:?} blocks nothing: a CharacterMovement brings its own capsule. \
                     Remove the Collider, or add a Sensor to find what is around the character"
                );
            }
        }
    }
}

fn sync_from_world<'w>(
    mut physics: ResMut<PhysicsWorld>,
    time: Res<FixedTime>,
    source: BodySource<'w>,
    mut characters: CharacterSource<'w>,
    mut requests: PlaceRequests,
    mut recovers: Taker<RagdollRecoverRequest>,
) {
    let BodySource {
        entities,
        surfaces,
        layers,
        colliders,
        mut runtimes,
        mut transforms,
        bodies,
        breakables,
        mut broken,
    } = source;
    physics.follow_layers(&layers);
    follow_breakables(
        &mut physics,
        entities,
        &surfaces,
        &colliders,
        &transforms,
        &breakables,
        &mut broken,
    );
    sync_people(
        &mut physics,
        entities,
        &mut characters,
        &mut transforms,
        &mut recovers,
        &time,
    );

    let changed = physics.find_changed_blocks(
        &surfaces,
        entities.local_peer(),
        &[
            &colliders,
            &breakables,
            &transforms,
            &characters.movements,
            characters.steering.changes(),
        ],
    );
    let (simulation, layers, mut shapes) = physics.parts();
    remove_stale_bodies(
        simulation,
        &changed,
        entities,
        &colliders,
        &transforms,
        &mut runtimes,
    );
    let mut second_shapes = Vec::new();
    let shapes = &mut shapes;
    sections::time("physics.sync.bodies", || {
        let of_changed = changed.iter().flat_map(|&block| colliders.iter_in(block));
        for (entity, collider, body, locked, sensor) in of_changed {
            let is_enabled =
                has_body(collider, body) && !simulation.breaking.broken.contains_key(&entity);
            let Some(transform) = transforms.get(entity).filter(|_| is_enabled) else {
                continue;
            };
            let is_character = simulation.characters.contains_key(&entity);
            if is_character && sensor.is_none() {
                second_shapes.push(entity);
                continue;
            }
            let wanted = read_wanted(
                (collider, body, locked, sensor.is_some()),
                layers,
                &surfaces,
                is_character,
                characters.steering.is_elsewhere(entity),
            );
            if simulation.can_become(entity, &wanted) {
                simulation.update_body(entity, transform, collider, wanted, shapes, time.delta_sec);
            } else {
                simulation.remove_body(entity, runtimes.get_mut(entity));
                let runtime = runtimes.get_mut(entity);
                simulation.add_body(entity, transform, collider, wanted, runtime, shapes);
            }
        }
    });

    let movables = Movables {
        entities,
        steering: &characters.steering,
        characters: &characters.movements,
        held: &characters.held,
        ragdolls: &characters.ragdoll_runtimes,
        bodies: &bodies,
    };
    let teleports = requests.teleports.take();
    simulation.teleport(teleports, &movables, &mut transforms, &mut runtimes);
    if time.delta_sec > 0.0 {
        simulation.set_velocities(requests.velocities.take(), &movables, &mut runtimes);
    }
    physics.warn_of_second_shapes(second_shapes);
    prepare_breakables(&mut physics, &changed, &breakables, &transforms);
    physics.far.let_go_of_leaving();
}

pub(crate) fn has_body(collider: &Collider, body: Option<&RigidBody>) -> bool {
    collider.enabled && body.is_none_or(|body| body.enabled)
}

fn prepare_breakables(
    physics: &mut PhysicsWorld,
    changed: &[EntityBlock],
    breakables: &Query<(EntityId, &'static Mesh, &'static BreakableRuntime)>,
    transforms: &Query<&'static mut Transform>,
) {
    for (entity, mesh, _) in changed.iter().flat_map(|&block| breakables.iter_in(block)) {
        if let Some(transform) = transforms.get(entity) {
            physics.prepare_to_break(entity, mesh, transform.scale);
        }
    }
}

/// The characters and the ragdolls that some of them have become.
fn sync_people<'w>(
    physics: &mut PhysicsWorld,
    entities: &Entities,
    characters: &mut CharacterSource<'w>,
    transforms: &mut Query<'w, &'static mut Transform>,
    recovers: &mut Taker<RagdollRecoverRequest>,
    time: &FixedTime,
) {
    let mut fallen = RagdollBodies {
        transforms,
        ragdolls: &mut characters.ragdoll_runtimes,
        characters: &mut characters.runtimes,
        steering: &characters.steering,
    };
    physics.simulation.announce_ragdolls(&mut fallen);
    if time.delta_sec > 0.0 {
        let requested = recovers.take().into_iter();
        let requested = requested.filter_map(|recover| entities.resolve(&recover.target));
        physics.recover_ragdolls(requested.collect(), entities, &mut fallen);
    }
    let (simulation, layers, _) = physics.parts();
    let ragdolls = &characters.ragdolls;
    simulation.sync_ragdolls(entities, ragdolls, &mut fallen, time.delta_sec);
    sync_characters(simulation, layers, entities, characters, transforms);
}

fn remove_stale_bodies(
    simulation: &mut Simulation,
    changed: &[EntityBlock],
    entities: &Entities,
    colliders: &Query<ColliderParts>,
    transforms: &Query<&'static mut Transform>,
    runtimes: &mut Query<&'static mut RigidBodyRuntime>,
) {
    let stale: Vec<EntityId> = (changed.iter())
        .flat_map(|&block| simulation.bodies_in(block))
        .filter(|entity| {
            let parts = colliders
                .get(*entity)
                .filter(|_| entities.is_alive(*entity));
            !transforms.contains(*entity)
                || !parts.is_some_and(|(_, collider, body, _, sensor)| {
                    let is_shape_of_character =
                        sensor.is_none() && simulation.characters.contains_key(entity);
                    has_body(collider, body) && !is_shape_of_character
                })
        })
        .collect();
    for entity in stale {
        simulation.remove_body(entity, runtimes.get_mut(entity));
    }
}

/// Puts the pieces of what is broken where its runtime component says.
fn follow_breakables(
    physics: &mut PhysicsWorld,
    entities: &Entities,
    surfaces: &SurfaceMaterialsParams,
    colliders: &Query<ColliderParts>,
    transforms: &Query<&'static mut Transform>,
    breakables: &Query<(EntityId, &'static Mesh, &'static BreakableRuntime)>,
    broken: &mut MessageWriter<BrokenMessage>,
) {
    physics.simulation.remember_parts();
    let mut still_broken = BTreeSet::new();
    for (entity, mesh, runtime) in breakables {
        if runtime.loose_pieces.is_empty() || !entities.is_alive(entity) {
            continue;
        }
        let (Some((_, collider, body, locked, sensor)), Some(transform)) =
            (colliders.get(entity), transforms.get(entity))
        else {
            continue;
        };
        if !has_body(collider, body) {
            continue;
        }
        still_broken.insert(entity);
        let parts = (collider, body, locked, sensor.is_some());
        let wanted = read_wanted(parts, &physics.layers, surfaces, false, false);
        let loosened = physics.follow_breakable(BreakableParts {
            entity,
            mesh: mesh.mesh_asset_path.as_ref(),
            runtime,
            transform,
            tag: Tag {
                entity,
                surface: collider.surface,
            },
            wanted,
        });
        if let Some(loosened) = loosened {
            physics.announce(loosened, entities, broken);
        }
    }
    physics.keep_broken(&still_broken);
}

fn sync_characters(
    simulation: &mut Simulation,
    layers: &Layers,
    entities: &Entities,
    source: &CharacterSource,
    transforms: &Query<&'static mut Transform>,
) {
    let wanted = |entity: EntityId| {
        let (_, movement) = source.movements.get(entity)?;
        let transform = transforms.get(entity)?;
        (movement.enabled && entities.is_alive(entity)).then_some((movement, transform))
    };
    let stale: Vec<EntityId> = (simulation.characters.keys().copied())
        .filter(|entity| wanted(*entity).is_none())
        .collect();
    for entity in stale {
        simulation.remove_character(entity);
    }
    for (entity, _) in &source.movements {
        let (Some((movement, transform)), Some(runtime)) =
            (wanted(entity), source.runtimes.get(entity))
        else {
            continue;
        };
        if let Some(character) = simulation.characters.get(&entity) {
            if character.movement != *movement || character.scale != transform.scale {
                simulation.edit_character(entity, |character| {
                    character.movement = movement.clone();
                    character.scale = transform.scale;
                });
            }
            continue;
        }
        let motion = (runtime.velocity_mps, runtime.using_crouch_shape);
        simulation.add_character(entity, movement, layers, transform, motion);
        if !physics_moves(source.held.contains(entity), runtime) {
            simulation.edit_character(entity, |character| {
                character.presence = if runtime.state == CharacterMovementState::Ragdoll {
                    Presence::Fallen
                } else {
                    Presence::Held
                };
                character.velocity_mps = Vec3::ZERO;
            });
        }
    }
}

pub(crate) fn read_wanted(
    (collider, body, locked, is_sensor): (&Collider, Option<&RigidBody>, Option<&LockedAxes>, bool),
    layers: &Layers,
    surfaces: &SurfaceMaterialsParams,
    is_character: bool,
    is_steered_elsewhere: bool,
) -> WantedBody {
    let surface = surfaces.of(collider.surface);
    let own = |value: f32, of_surface: f32| if value >= 0.0 { value } else { of_surface };
    let mut body = body.cloned().unwrap_or(RigidBody {
        motion_kind: BodyMotionKind::Static,
        ..RigidBody::default()
    });
    let locked = locked.cloned().unwrap_or_default();
    if is_character {
        // Its sensor goes where the character goes.
        body.motion_kind = BodyMotionKind::Kinematic;
    } else if locks_everything(&locked) {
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
pub struct Pushes<'w> {
    impulses: Taker<'w, BodyImpulseRequest>,
    waters: Taker<'w, BodyBuoyancyRequest>,
}

pub fn step(
    mut physics: ResMut<PhysicsWorld>,
    time: Res<FixedTime>,
    entities: &Entities,
    mut pushes: Pushes,
    mut breaks: Breaks,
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
    physics.break_things(entities, &mut breaks);
    let waters = pushes.waters.take().into_iter();
    let waters: Vec<_> = waters
        .filter_map(|water| Some((entities.resolve(&water.target)?, water)))
        .collect();
    let floated = physics.simulation.float(&waters, time.delta_sec);
    for contact in physics.advance(time.delta_sec, entities) {
        contacts.write(contact.clone());
    }
    physics.simulation.end_floating(&floated);
    sections::time("physics.step.characters", || {
        physics.step_characters(entities, characters, time.delta_sec);
    });
    sections::time("physics.step.sensors", || {
        update_sensors(&physics, entities, sensors);
    });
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
    let cos = current.rotation.normalize().dot(rotation).abs();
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
    bodies: Query<'w, (EntityId, &'static mut RigidBodyRuntime)>,
    characters: Query<'w, &'static mut CharacterMovementRuntime>,
    ragdolls: Query<'w, &'static Ragdoll>,
    ragdoll_runtimes: Query<'w, &'static mut RagdollRuntime>,
}

fn sync_to_world<'w>(
    mut physics: ResMut<PhysicsWorld>,
    time: Res<FixedTime>,
    entities: &Entities,
    steering: Steering<'w>,
    held: Query<&CharacterExternalControl>,
    moved: MovedParts<'w>,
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
        steering: &steering,
    };
    physics.follow_ragdolls(entities, &ragdolls, fallen, time.delta_sec);
    let PhysicsWorld {
        simulation,
        warned_moved_by_others,
        ..
    } = &mut *physics;
    let simulation = &mut **simulation;
    for (&entity, character) in &simulation.characters {
        let runtime = characters.get(entity);
        let is_moved = runtime.is_none_or(|it| physics_moves(held.contains(entity), it));
        let is_led = character.presence == Presence::OutOfSight;
        if is_led || !entities.is_alive(entity) || !is_moved || steering.is_elsewhere(entity) {
            continue;
        }
        if let Some(mut transform) = transforms.get_mut(entity) {
            transform.edit(|transform| {
                (transform.position, transform.rotation) = (character.position, character.rotation);
            });
        }
    }
    for &entity in &simulation.moving {
        let Some(body) = (simulation.bodies.get_mut(&entity).map(Arc::make_mut))
            .filter(|_| entities.is_alive(entity))
        else {
            continue;
        };
        if let Some(handle) = body
            .handle
            .filter(|_| body.motion() == BodyMotionKind::Dynamic)
        {
            let moved = &simulation.rapier.bodies[handle];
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
    }
    for (entity, runtime) in &mut runtimes {
        let moving = simulation.bodies.get(&entity).and_then(|body| body.handle);
        let moving = moving.map(|handle| &simulation.rapier.bodies[handle]);
        (
            runtime.linear_velocity_mps,
            runtime.angular_velocity_rad_per_sec,
        ) = match moving {
            Some(moving) => (moving.linvel().as_vec3(), moving.angvel().as_vec3()),
            // An edit in a pause and its undo lose nothing.
            None if time.delta_sec <= 0.0 => continue,
            None => (Vec3::ZERO, Vec3::ZERO),
        };
    }
}
