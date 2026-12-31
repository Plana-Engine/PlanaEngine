//! The bodies that stand for entities with a `Collider`.

use std::collections::{BTreeMap, BTreeSet};
use std::num::NonZeroU32;
use std::sync::Arc;

use plana_core::background;
use plana_core::math::{Quat, Vec3, WorldPosition};
use plana_core::string_id::StringId;
use plana_world::changes::{EntityBlock, SeenChanges};
use plana_world::components::Transform;
use plana_world::entity::EntityId;
use rapier3d_f64::parry::bounding_volume::BoundingVolume;
use rapier3d_f64::prelude::{
    ActiveEvents, CCDSolver, CoefficientCombineRule, ColliderBuilder, ColliderHandle,
    CollisionPipeline, Group, InteractionGroups, InteractionTestMode, PhysicsPipeline,
    PhysicsWorld as RapierWorld, Pose, QueryFilter, Real, RigidBodyActivation, RigidBodyBuilder,
    RigidBodyHandle, SharedShape, Vector,
};

use crate::breaking::Breaking;
use crate::buoyancy::WaterOfBody;
use crate::components::{
    BodyMotionKind, Collider, CollisionMessage, LockedAxes, RigidBody, RigidBodyRuntime,
};
use crate::convert::{pose, vector};
use crate::layers::Layers;
use crate::limbs::ActiveRagdoll;
use crate::pieces::PreparedPieces;
use crate::shapes::{ColliderShape, ShapeBuilder, ShapePart};
use crate::surface::SurfaceMaterialsParams;
use crate::tag::Tag;
use crate::walker::Character;

/// What a change of the components changes in the body that is there.
#[derive(Clone, Debug, PartialEq)]
pub(crate) struct BodySettings {
    pub body: RigidBody,
    pub locked: LockedAxes,
    pub friction: f32,
    pub restitution: f32,
}

/// What the components of an entity ask for.
#[derive(Clone, Debug, PartialEq)]
pub(crate) struct WantedBody {
    pub settings: BodySettings,
    pub layer: StringId,
    pub groups: InteractionGroups,
    pub is_sensor: bool,
}

#[derive(Clone)]
pub(crate) struct Body {
    /// A static body has only colliders in Rapier: its bodies are large, and most of a level stands still.
    pub handle: Option<RigidBodyHandle>,
    pub collider: ColliderHandle,
    /// Those of the other parts of its shape.
    more_colliders: Vec<ColliderHandle>,
    pub wanted: WantedBody,
    pub shape: ColliderShape,
    /// Kept ready for the first hit on a `Breakable`.
    pub pieces: Option<Arc<PreparedPieces>>,
    component: Collider,
    /// What the entity's Transform said or was given last.
    pub position: WorldPosition,
    pub rotation: Quat,
    scale: Vec3,
    teleport_serial: u32,
    /// The step before which it has its initial velocity; none when it goes on with one it had.
    starts_at_step: Option<u64>,
}

impl Body {
    /// Where physics has it.
    pub fn place(&self) -> Transform {
        Transform {
            position: self.position,
            rotation: self.rotation,
            scale: self.scale,
            ..Transform::default()
        }
    }
    pub fn motion(&self) -> BodyMotionKind {
        self.wanted.settings.body.motion_kind
    }
    pub fn colliders(&self) -> impl Iterator<Item = ColliderHandle> + use<> {
        // A copy, so that the colliders can be changed on the way.
        std::iter::once(self.collider).chain(self.more_colliders.clone())
    }
}

/// Everything that a step changes.
pub struct Simulation {
    pub(crate) rapier: RapierWorld,
    /// A copy for a snapshot has those in common that did not change since.
    pub(crate) bodies: BTreeMap<EntityId, Arc<Body>>,
    /// The bodies that are not static.
    pub(crate) moving: BTreeSet<EntityId>,
    /// The grounds in which feet can sink when it rains.
    pub(crate) muddy: BTreeSet<EntityId>,
    /// What of the components the bodies follow already.
    pub(crate) seen: SeenChanges,
    /// Their body no longer follows the components, though these did not change.
    pub(crate) unsynced: BTreeSet<EntityId>,
    pub(crate) characters: BTreeMap<EntityId, Character>,
    pub(crate) ragdolls: BTreeMap<EntityId, ActiveRagdoll>,
    /// Those of which the world does not know yet, with the velocity they started with.
    pub(crate) started_ragdolls: BTreeMap<EntityId, Vec3>,
    pub(crate) breaking: Breaking,
    pub(crate) contacts: Vec<CollisionMessage>,
    /// The water that each body was in at its last step, or when it fell asleep; by the raw parts of its handle, which
    /// have an order.
    pub(crate) water_of: BTreeMap<(u32, u32), WaterOfBody>,
    pub(crate) steps: u64,
}

impl Clone for Simulation {
    fn clone(&self) -> Self {
        let from = &self.rapier;
        // Names every field, so that a new one of Rapier does not compile until it is here.
        let rapier = RapierWorld {
            gravity: from.gravity,
            integration_parameters: from.integration_parameters,
            islands: from.islands.clone(),
            broad_phase: from.broad_phase.clone(),
            narrow_phase: from.narrow_phase.clone(),
            bodies: from.bodies.clone(),
            colliders: from.colliders.clone(),
            impulse_joints: from.impulse_joints.clone(),
            multibody_joints: from.multibody_joints.clone(),
            soft_bodies: from.soft_bodies.clone(),
            // Scratch memory.
            physics_pipeline: PhysicsPipeline::new(),
            collision_pipeline: CollisionPipeline::new(),
            ccd_solver: CCDSolver::new(),
        };
        Self {
            rapier,
            bodies: self.bodies.clone(),
            moving: self.moving.clone(),
            muddy: self.muddy.clone(),
            seen: self.seen.clone(),
            unsynced: self.unsynced.clone(),
            characters: self.characters.clone(),
            ragdolls: self.ragdolls.clone(),
            started_ragdolls: self.started_ragdolls.clone(),
            breaking: self.breaking.clone(),
            contacts: self.contacts.clone(),
            water_of: self.water_of.clone(),
            steps: self.steps,
        }
    }
}

/// The large parts take long to free, and snapshots of a world are dropped in the middle of a play.
impl Drop for Simulation {
    fn drop(&mut self) {
        let rapier = std::mem::replace(&mut self.rapier, RapierWorld::new());
        let bodies = std::mem::take(&mut self.bodies);
        background::spawn("physics.free_world", move || drop((rapier, bodies)));
    }
}

impl Default for Simulation {
    fn default() -> Self {
        Self {
            rapier: RapierWorld::new(),
            bodies: BTreeMap::new(),
            moving: BTreeSet::new(),
            muddy: BTreeSet::new(),
            seen: SeenChanges::default(),
            unsynced: BTreeSet::new(),
            characters: BTreeMap::new(),
            ragdolls: BTreeMap::new(),
            started_ragdolls: BTreeMap::new(),
            breaking: Breaking::default(),
            contacts: Vec::new(),
            water_of: BTreeMap::new(),
            steps: 0,
        }
    }
}

fn locked_axes(locked: &LockedAxes) -> rapier3d_f64::prelude::LockedAxes {
    use rapier3d_f64::prelude::LockedAxes as Axes;
    let axes = [
        (locked.lock_translation_x, Axes::TRANSLATION_LOCKED_X),
        (locked.lock_translation_y, Axes::TRANSLATION_LOCKED_Y),
        (locked.lock_translation_z, Axes::TRANSLATION_LOCKED_Z),
        (locked.lock_rotation_x, Axes::ROTATION_LOCKED_X),
        (locked.lock_rotation_y, Axes::ROTATION_LOCKED_Y),
        (locked.lock_rotation_z, Axes::ROTATION_LOCKED_Z),
    ];
    axes.into_iter()
        .filter_map(|(is_locked, axis)| is_locked.then_some(axis))
        .collect()
}

/// Rapier lets a body go on along an axis that is locked, only nothing pushes it there.
pub(crate) fn stop_along_locked_axes(body: &mut rapier3d_f64::prelude::RigidBody) {
    use rapier3d_f64::prelude::LockedAxes as Axes;
    let locked = body.locked_axes();
    if locked.is_empty() {
        return;
    }
    let free = |axis| if locked.contains(axis) { 0.0 } else { 1.0 };
    let linear = Vector::new(
        free(Axes::TRANSLATION_LOCKED_X),
        free(Axes::TRANSLATION_LOCKED_Y),
        free(Axes::TRANSLATION_LOCKED_Z),
    );
    let angular = Vector::new(
        free(Axes::ROTATION_LOCKED_X),
        free(Axes::ROTATION_LOCKED_Y),
        free(Axes::ROTATION_LOCKED_Z),
    );
    body.set_linvel(body.linvel() * linear, false);
    body.set_angvel(body.angvel() * angular, false);
}

pub(crate) fn locks_everything(locked: &LockedAxes) -> bool {
    locked_axes(locked).is_all()
}

/// A sensor is on its layer for queries, but touches nothing.
pub(crate) fn groups_of(layers: &Layers, layer: u8, is_sensor: bool) -> InteractionGroups {
    let collides_with = if is_sensor {
        Group::NONE
    } else {
        Group::from_bits_retain(layers.collisions_of(layer).0)
    };
    let layer = Group::from_bits_retain(1 << layer);
    InteractionGroups::new(layer, collides_with, InteractionTestMode::And)
}

/// Friction and restitution.
fn slide_and_bounce(
    part: &ShapePart,
    component: &Collider,
    settings: &BodySettings,
    surfaces: &SurfaceMaterialsParams,
) -> (f32, f32) {
    let own = part.surface.map(|surface| surfaces.of(surface));
    let of = |overridden: f32, own: Option<f32>, whole: f32| {
        own.filter(|_| overridden < 0.0).unwrap_or(whole)
    };
    (
        of(
            component.override_friction,
            own.map(|own| own.friction),
            settings.friction,
        ),
        of(
            component.override_restitution,
            own.map(|own| own.restitution),
            settings.restitution,
        ),
    )
}

/// Rapier works out the mass of a shape from all its triangles, which takes long for a ground. Nothing asks for that of
/// what stands.
fn masses_kg(body: &RigidBody, shape: &ColliderShape) -> Vec<Real> {
    if body.motion_kind == BodyMotionKind::Static {
        return vec![0.0; shape.parts.len()];
    }
    let whole = Real::from(body.mass_kg);
    let shares = shape.shares_of_mass().into_iter();
    shares.map(|share| whole * share).collect()
}

/// A capsule, box and so on that belongs to an entity.
pub(crate) fn collider_for(
    shape: &SharedShape,
    pose: Pose,
    tag: Tag,
    (friction, restitution): (f32, f32),
    groups: InteractionGroups,
) -> ColliderBuilder {
    ColliderBuilder::new(shape.clone())
        .position(pose)
        .user_data(tag.to_bits())
        .collision_groups(groups)
        // Of the pair ice and rubber, neither decides alone; the livelier one makes a pair bounce.
        .friction(friction.into())
        .friction_combine_rule(CoefficientCombineRule::GeometricMean)
        .restitution(restitution.into())
        .restitution_combine_rule(CoefficientCombineRule::Max)
        .active_events(ActiveEvents::COLLISION_EVENTS)
}

impl Simulation {
    /// By index.
    pub(crate) fn bodies_in(&self, block: EntityBlock) -> impl Iterator<Item = EntityId> {
        let indices = block.indices();
        let first = |index| EntityId {
            index,
            generation: NonZeroU32::MIN,
        };
        let bodies = self.bodies.range(first(indices.start)..first(indices.end));
        bodies.map(|(entity, _)| *entity)
    }

    pub(crate) fn add_body(
        &mut self,
        entity: EntityId,
        transform: &Transform,
        component: &Collider,
        wanted: WantedBody,
        runtime: Option<&mut RigidBodyRuntime>,
        shapes: &mut ShapeBuilder,
    ) {
        let BodySettings { body, locked, .. } = &wanted.settings;
        let place = pose(transform.position, transform.rotation);
        let mut builder = if body.motion_kind == BodyMotionKind::Dynamic {
            RigidBodyBuilder::dynamic()
        } else {
            RigidBodyBuilder::kinematic_position_based()
        }
        .pose(place)
        .locked_axes(locked_axes(locked))
        .linear_damping(body.linear_damping_per_sec.into())
        .angular_damping(body.angular_damping_per_sec.into())
        .gravity_scale(body.gravity_scale.into())
        .ccd_enabled(body.continuous_collision_detection)
        .can_sleep(body.allow_sleeping);
        let before = runtime.as_ref().filter(|runtime| runtime.had_body);
        let starts_at_step = before.is_none().then_some(self.steps);
        if body.motion_kind == BodyMotionKind::Dynamic {
            // A body that is made again goes on with the velocity it had.
            let (linear, angular) = match before {
                Some(runtime) => (
                    runtime.linear_velocity_mps,
                    runtime.angular_velocity_rad_per_sec,
                ),
                None => (
                    body.initial_linear_velocity_mps,
                    body.initial_angular_velocity_rad_per_sec,
                ),
            };
            builder = builder.linvel(vector(linear)).angvel(vector(angular));
        }
        if let Some(runtime) = runtime {
            runtime.had_body = true;
        }
        let shape = shapes.build(component, transform.scale, body.motion_kind);
        let masses_kg = masses_kg(body, &shape);
        let is_static = body.motion_kind == BodyMotionKind::Static;
        let make = |(part, &mass_kg): (&ShapePart, &Real)| {
            let tag = Tag {
                entity,
                surface: part.surface.unwrap_or(component.surface),
            };
            let material = slide_and_bounce(part, component, &wanted.settings, shapes.surfaces);
            let pose = if is_static {
                place * part.pose
            } else {
                part.pose
            };
            collider_for(&part.shape, pose, tag, material, wanted.groups)
                .sensor(wanted.is_sensor)
                .mass(mass_kg)
        };
        let mut parts = shape.parts.iter().zip(&masses_kg).map(make);
        let first = parts.next().expect("a shape has a part");
        let handle = (!is_static).then(|| self.rapier.insert_body(builder));
        let collider = self.rapier.insert_collider(first, handle);
        let more_colliders = parts
            .map(|more| self.rapier.insert_collider(more, handle))
            .collect();
        if let Some(handle) = handle {
            stop_along_locked_axes(&mut self.rapier.bodies[handle]);
        }
        let body = Body {
            handle,
            collider,
            more_colliders,
            wanted,
            shape,
            pieces: None,
            component: component.clone(),
            position: transform.position,
            rotation: transform.rotation.normalize(),
            scale: transform.scale,
            teleport_serial: transform.teleport_serial,
            starts_at_step,
        };
        for collider in body.colliders() {
            self.show_to_queries(collider);
        }
        if body.motion() != BodyMotionKind::Static {
            self.moving.insert(entity);
        }
        self.note_mud(entity, &body.shape);
        self.bodies.insert(entity, Arc::new(body));
    }

    fn note_mud(&mut self, entity: EntityId, shape: &ColliderShape) {
        if shape.meshes().any(|mesh| mesh.has_mud()) {
            self.muddy.insert(entity);
        } else {
            self.muddy.remove(&entity);
        }
    }

    /// Rapier itself shows a change to queries only in the next step.
    pub(crate) fn show_to_queries(&mut self, collider: ColliderHandle) {
        let rapier = &mut self.rapier;
        let Some(moved) = rapier.colliders.get_mut(collider) else {
            return;
        };
        if let Some(body) = moved.parent().and_then(|body| rapier.bodies.get(body)) {
            let in_body = moved.position_wrt_parent().copied().unwrap_or_default();
            moved.set_position(*body.position() * in_body);
        }
        let bounds = moved.compute_aabb();
        if bounds.mins.is_finite() && bounds.maxs.is_finite() {
            (rapier.broad_phase).set_aabb(&rapier.integration_parameters, collider, bounds);
        }
    }

    /// A body that has not moved yet has no velocity of its own to go on with.
    fn waits_for_first_step(&self, body: &Body) -> bool {
        body.starts_at_step == Some(self.steps)
    }

    /// `runtime` keeps its velocity for the body that may be made after it.
    pub(crate) fn remove_body(&mut self, entity: EntityId, runtime: Option<&mut RigidBodyRuntime>) {
        let Some(body) = self.bodies.remove(&entity) else {
            return;
        };
        self.moving.remove(&entity);
        self.muddy.remove(&entity);
        if let Some(runtime) = runtime.filter(|_| self.waits_for_first_step(&body)) {
            runtime.had_body = false;
        }
        for collider in body.colliders() {
            self.wake_touching(collider);
        }
        if let Some(handle) = body.handle {
            self.rapier.remove_body(handle);
        } else {
            for collider in body.colliders() {
                self.rapier.remove_collider(collider);
            }
        }
    }

    pub(crate) fn wake_touching(&mut self, collider: ColliderHandle) {
        let reach = self.rapier.integration_parameters.prediction_distance() + 0.02;
        let bounds = self.rapier.colliders[collider]
            .compute_aabb()
            .loosened(reach);
        let touching: Vec<_> = (self.rapier)
            .intersect_aabb_conservative(bounds, QueryFilter::only_dynamic())
            .filter_map(|(_, other)| other.parent())
            .collect();
        for body in touching {
            self.rapier.wake_up(body, true);
        }
    }

    /// Puts a body somewhere else at once. The bodies that rested on it, and those it now touches, wake with it.
    pub(crate) fn place(&mut self, entity: EntityId, position: WorldPosition, rotation: Quat) {
        let Some(body) = self.bodies.get_mut(&entity).map(Arc::make_mut) else {
            return;
        };
        body.position = position;
        body.rotation = rotation;
        let (handle, colliders) = (body.handle, body.colliders());
        let parts: Vec<_> = body.shape.parts.iter().map(|part| part.pose).collect();
        for collider in body.colliders() {
            self.wake_touching(collider);
        }
        let place = pose(position, rotation);
        if let Some(handle) = handle {
            self.rapier.bodies[handle].set_position(place, true);
        }
        for (collider, in_body) in colliders.zip(parts) {
            if handle.is_none() {
                self.rapier.colliders[collider].set_position(place * in_body);
            }
            self.show_to_queries(collider);
            self.wake_touching(collider);
        }
    }

    /// Whether the body that is there can become the wanted one.
    pub(crate) fn can_become(&self, entity: EntityId, wanted: &WantedBody) -> bool {
        self.bodies
            .get(&entity)
            .is_some_and(|body| body.motion() == wanted.settings.body.motion_kind)
    }

    pub(crate) fn update_body(
        &mut self,
        entity: EntityId,
        transform: &Transform,
        component: &Collider,
        wanted: WantedBody,
        shapes: &mut ShapeBuilder,
        delta_sec: f32,
    ) {
        let Some(body) = self.bodies.get(&entity) else {
            return;
        };
        let is_same_shape = body.scale == transform.scale
            && has_same_shape(&body.component, component)
            && !body.shape.is_outdated();
        if !is_same_shape {
            let shape = shapes.build(component, transform.scale, wanted.settings.body.motion_kind);
            self.replace_shape(entity, component, transform.scale, shape);
        }
        let last = &self.bodies[&entity].wanted;
        let is_same_layer = last.groups == wanted.groups && last.is_sensor == wanted.is_sensor;
        if !is_same_layer {
            self.replace_layer(entity, &wanted);
        }
        if self.bodies[&entity].wanted != wanted {
            self.apply_settings(entity, wanted);
        }
        self.apply_surfaces(entity, component, shapes.surfaces);
        self.follow_transform(entity, transform, delta_sec);
    }

    fn replace_shape(
        &mut self,
        entity: EntityId,
        component: &Collider,
        scale: Vec3,
        shape: ColliderShape,
    ) {
        let body = &self.bodies[&entity];
        let (handle, wanted) = (body.handle, body.wanted.clone());
        let place = pose(body.position, body.rotation);
        let before: Vec<ColliderHandle> = body.colliders().collect();
        let mut colliders = Vec::new();
        for &collider in &before {
            self.wake_touching(collider);
        }
        let masses_kg = masses_kg(&wanted.settings.body, &shape);
        for (index, (part, mass_kg)) in shape.parts.iter().zip(masses_kg).enumerate() {
            let surface = part.surface.unwrap_or(component.surface);
            let tag = Tag { entity, surface };
            let pose = if handle.is_none() {
                place * part.pose
            } else {
                part.pose
            };
            let collider = if let Some(&collider) = before.get(index) {
                let changed = &mut self.rapier.colliders[collider];
                changed.set_shape(part.shape.clone());
                changed.set_mass(mass_kg);
                if handle.is_none() {
                    changed.set_position(pose);
                } else {
                    changed.set_position_wrt_parent(pose);
                }
                changed.user_data = tag.to_bits();
                collider
            } else {
                let settings = &wanted.settings;
                let material = (settings.friction, settings.restitution);
                let more = collider_for(&part.shape, pose, tag, material, wanted.groups);
                let more = more.sensor(wanted.is_sensor).mass(mass_kg);
                self.rapier.insert_collider(more, handle)
            };
            colliders.push(collider);
            self.show_to_queries(collider);
            self.wake_touching(collider);
        }
        self.note_mud(entity, &shape);
        for &unneeded in before.iter().skip(shape.parts.len()) {
            self.rapier.remove_collider(unneeded);
        }
        if let Some(body) = self.bodies.get_mut(&entity).map(Arc::make_mut) {
            if let Some(handle) = handle {
                self.rapier.wake_up(handle, true);
            }
            body.component = component.clone();
            body.scale = scale;
            body.shape = shape;
            body.more_colliders = colliders.split_off(1);
        }
    }

    /// Whom it touches from now on. Those that rested on it wake.
    fn replace_layer(&mut self, entity: EntityId, wanted: &WantedBody) {
        let body = &self.bodies[&entity];
        let handle = body.handle;
        for collider in body.colliders() {
            let changed = &mut self.rapier.colliders[collider];
            changed.set_collision_groups(wanted.groups);
            changed.set_sensor(wanted.is_sensor);
            self.wake_touching(collider);
        }
        if let Some(handle) = handle {
            self.rapier.wake_up(handle, true);
        }
    }

    /// How the parts of a body slide and bounce.
    fn apply_surfaces(
        &mut self,
        entity: EntityId,
        component: &Collider,
        surfaces: &SurfaceMaterialsParams,
    ) {
        let body = &self.bodies[&entity];
        for (collider, part) in body.colliders().zip(&body.shape.parts) {
            let settings = &body.wanted.settings;
            let (friction, restitution) = slide_and_bounce(part, component, settings, surfaces);
            let (friction, restitution) = (friction.into(), restitution.into());
            let known = &self.rapier.colliders[collider];
            if known.friction() != friction || known.restitution() != restitution {
                let changed = &mut self.rapier.colliders[collider];
                changed.set_friction(friction);
                changed.set_restitution(restitution);
            }
        }
    }

    fn apply_settings(&mut self, entity: EntityId, wanted_body: WantedBody) {
        let waits = self.waits_for_first_step(&self.bodies[&entity]);
        let Some(body) = self.bodies.get_mut(&entity).map(Arc::make_mut) else {
            return;
        };
        let settings = &wanted_body.settings;
        let (wanted, last) = (&settings.body, &body.wanted.settings);
        if wanted.mass_kg != last.body.mass_kg {
            for (collider, mass_kg) in body.colliders().zip(masses_kg(wanted, &body.shape)) {
                self.rapier.colliders[collider].set_mass(mass_kg);
            }
        }
        let Some(handle) = body.handle else {
            body.wanted = wanted_body;
            return;
        };
        let moved = &mut self.rapier.bodies[handle];
        moved.set_gravity_scale(wanted.gravity_scale.into(), false);
        moved.enable_ccd(wanted.continuous_collision_detection);
        moved.set_linear_damping(wanted.linear_damping_per_sec.into());
        moved.set_angular_damping(wanted.angular_damping_per_sec.into());
        moved.set_locked_axes(locked_axes(&settings.locked), false);
        let rules = if wanted.allow_sleeping {
            RigidBodyActivation::active()
        } else {
            RigidBodyActivation::cannot_sleep()
        };
        let sleep = moved.activation_mut();
        sleep.normalized_linear_threshold = rules.normalized_linear_threshold;
        sleep.angular_threshold = rules.angular_threshold;
        let starts = |body: &RigidBody| {
            let angular = body.initial_angular_velocity_rad_per_sec;
            (body.initial_linear_velocity_mps, angular)
        };
        if waits && moved.is_dynamic() && starts(wanted) != starts(&last.body) {
            moved.set_linvel(vector(wanted.initial_linear_velocity_mps), false);
            moved.set_angvel(vector(wanted.initial_angular_velocity_rad_per_sec), false);
        }
        stop_along_locked_axes(moved);
        // A body that fell asleep under the old rules may have to move under the new ones, such as an axis set free.
        if *wanted != last.body || settings.locked != last.locked {
            self.rapier.wake_up(handle, true);
        }
        body.wanted = wanted_body;
    }

    fn follow_transform(&mut self, entity: EntityId, transform: &Transform, delta_sec: f32) {
        let Some(shared) = self.bodies.get_mut(&entity) else {
            return;
        };
        let has_teleported = transform.teleport_serial != shared.teleport_serial;
        let rotation = transform.rotation.normalize();
        let is_there = transform.position == shared.position && rotation == shared.rotation;
        // Snapshots go on to have in common what stays the same.
        if is_there && !has_teleported {
            return;
        }
        let body = Arc::make_mut(shared);
        body.teleport_serial = transform.teleport_serial;
        if is_there || body.motion() == BodyMotionKind::Dynamic {
            return;
        }
        if body.motion() == BodyMotionKind::Kinematic && !has_teleported && delta_sec > 0.0 {
            body.position = transform.position;
            body.rotation = rotation;
            let target = pose(transform.position, rotation);
            if let Some(handle) = body.handle {
                self.rapier.bodies[handle].set_next_kinematic_position(target);
            }
        } else {
            self.place(entity, transform.position, rotation);
        }
    }
}

/// Everything that `ShapeBuilder::build` reads, and the surface.
fn has_same_shape(a: &Collider, b: &Collider) -> bool {
    a.shape == b.shape
        && a.half_extents_m == b.half_extents_m
        && a.radius_m == b.radius_m
        && a.cylinder_half_height_m == b.cylinder_half_height_m
        && a.local_offset_m == b.local_offset_m
        && a.local_rotation == b.local_rotation
        && a.surface == b.surface
        && a.mesh_asset_path == b.mesh_asset_path
}
