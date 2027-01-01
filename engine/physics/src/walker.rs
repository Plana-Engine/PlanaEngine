//! The capsule of a character in the physics world: what it stands on, how far it gets and what it pushes.

use plana_core::math::{Quat, Vec3, WorldPosition};
use plana_world::components::Transform;
use plana_world::entity::EntityId;
use rapier3d_f64::parry::query::PersistentQueryDispatcher;
use rapier3d_f64::parry::{self, bounding_volume::BoundingVolume};
use rapier3d_f64::prelude::{
    Capsule, Collider, ColliderBuilder, ColliderHandle, Group, InteractionGroups, Pose,
    QueryFilterFlags, QueryPipeline, Ray, Real, RigidBody, RigidBodyBuilder, RigidBodyHandle,
    Vector,
};

use crate::bodies::{Simulation, groups_of};
use crate::character::CharacterMovement;
use crate::convert::{point, pose, position_of, vector};
use crate::layers::{LayerMask, Layers};
use crate::slide::{Footing, GAP_M, Hit, Slider, flatness_of, is_edge_flat};
use crate::surface::SurfaceType;
use crate::tag::Tag;

const TOUCH_M: Real = GAP_M + 0.01;

#[derive(Clone)]
pub(crate) struct Character {
    pub body: RigidBodyHandle,
    pub collider: ColliderHandle,
    pub movement: CharacterMovement,
    pub scale: Vec3,
    /// The feet.
    pub position: WorldPosition,
    pub rotation: Quat,
    /// What it asked for last, whether or not something stopped it.
    pub velocity_mps: Vec3,
    pub is_crouching: bool,
    pub presence: Presence,
    /// How far others pushed it since its last move.
    pub pushed: Vector,
    stands_on: Option<RigidBodyHandle>,
    collides_with: Group,
}

/// What the rest of the world finds of a character.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum Presence {
    /// There to bump into.
    Walks,
    /// Another system moves it. Only sensors find it.
    Held,
    /// Its ragdoll is there instead.
    Fallen,
    /// Too far away to see: it goes its way without meeting anything.
    OutOfSight,
}

#[derive(Clone, Copy, Debug)]
pub(crate) struct Ground {
    collider: ColliderHandle,
    point: Vector,
    pub surface: SurfaceType,
    pub is_steep: bool,
    /// Held up from several sides together: in a ditch, or between two rocks.
    pub is_wedged: bool,
}

/// How a character moves in one tick.
#[derive(Clone, Copy, Debug)]
pub(crate) struct Slide {
    pub displacement_m: Vector,
    /// On its feet it follows the ground down; else it slips off every edge.
    pub has_support: bool,
    /// A step takes it over the edge at once, so one that only sways in place must not climb.
    pub climbs_steps: bool,
    pub leaves_ground: bool,
}

fn capsule_of(movement: &CharacterMovement, is_crouching: bool, scale: Vec3) -> Capsule {
    let size = movement.capsule(is_crouching, scale);
    Capsule::new_y(size.cylinder_half_height_m.into(), size.radius_m.into())
}

/// From the feet to the middle of the capsule.
fn rise_of(capsule: &Capsule) -> Vector {
    Vector::Y * (capsule.half_height() + capsule.radius + GAP_M)
}

fn slope_limit_rad(movement: &CharacterMovement) -> Real {
    Real::from(movement.max_slope_angle_deg.0).to_radians()
}

impl Character {
    pub fn is_standing(&self) -> bool {
        self.stands_on.is_some()
    }

    fn capsule(&self) -> Capsule {
        capsule_of(&self.movement, self.is_crouching, self.scale)
    }

    fn feet(&self) -> Vector {
        point(self.position)
    }

    fn pose(&self) -> Pose {
        Pose::from_translation(self.feet() + rise_of(&self.capsule()))
    }

    fn slider<'a>(&self, bodies: QueryPipeline<'a>) -> Slider<'a> {
        Slider {
            bodies,
            capsule: self.capsule(),
            steepest: slope_limit_rad(&self.movement).cos(),
        }
    }
}

/// What a character may bump into.
struct Obstacles<'a> {
    simulation: &'a Simulation,
    layers: LayerMask,
    entity: EntityId,
    meets_characters: bool,
    left_out: Option<RigidBodyHandle>,
}

impl Obstacles<'_> {
    fn blocks(&self, handle: ColliderHandle, collider: &Collider) -> bool {
        let entity = Tag::of(collider).entity;
        if collider.is_sensor()
            || !collider.is_enabled()
            || entity == self.entity
            || (self.left_out.is_some() && collider.parent() == self.left_out)
        {
            return false;
        }
        let characters = &self.simulation.characters;
        if let Some(other) = characters
            .get(&entity)
            .filter(|other| other.collider == handle)
        {
            return other.presence == Presence::Walks
                && other.movement.collides_with_characters
                && self.meets_characters;
        }
        let layer = LayerMask(collider.collision_groups().memberships.bits());
        self.layers.overlaps(layer)
    }

    fn ask<T>(&self, question: impl FnOnce(QueryPipeline) -> T) -> T {
        let blocks = |handle, collider: &Collider| self.blocks(handle, collider);
        let filter = rapier3d_f64::prelude::QueryFilter::new().predicate(&blocks);
        question(self.simulation.rapier.query_pipeline_with_filter(filter))
    }
}

/// What a moving character hit first on a body or another character.
struct Bump {
    collider: ColliderHandle,
    point: Vector,
    /// Horizontal, from the character into what it hit.
    direction: Vector,
    /// How far the character wanted to go into it, whatever is left of that way.
    wanted_m: Real,
    remaining_m: Real,
}

/// What a character does to others; it takes effect once the character is done.
enum Push {
    OnCharacter(EntityId, Vector),
    OnBody {
        body: RigidBodyHandle,
        impulse_ns: Vector,
        point: Vector,
    },
    Weight {
        body: RigidBodyHandle,
        impulse_ns: Vector,
        point: Vector,
        is_new: bool,
    },
}

/// A character on its way through one tick. It changes nothing but itself, so that several can walk at once.
pub(crate) struct Walk<'a> {
    simulation: &'a Simulation,
    layers: &'a Layers,
    entity: EntityId,
    pub character: Character,
    pushes: Vec<Push>,
}

/// What a walk came to.
pub(crate) struct Walked {
    entity: EntityId,
    character: Character,
    pushes: Vec<Push>,
}

impl Simulation {
    /// `None` for somebody without a body here.
    pub(crate) fn begin_walk<'a>(
        &'a self,
        entity: EntityId,
        layers: &'a Layers,
    ) -> Option<Walk<'a>> {
        Some(Walk {
            simulation: self,
            layers,
            entity,
            character: self.characters.get(&entity)?.clone(),
            pushes: Vec::new(),
        })
    }

    pub(crate) fn finish_walk(&mut self, walked: Walked) {
        self.characters.insert(walked.entity, walked.character);
        self.refresh_character(walked.entity);
        for push in walked.pushes {
            match push {
                Push::OnCharacter(other, way) => {
                    if let Some(other) = self.characters.get_mut(&other) {
                        other.pushed += way;
                    }
                }
                Push::OnBody {
                    body,
                    impulse_ns,
                    point,
                } => {
                    if let Some(body) = self.rapier.bodies.get_mut(body) {
                        body.apply_impulse_at_point(impulse_ns, point, true);
                    }
                }
                Push::Weight {
                    body,
                    impulse_ns,
                    point,
                    is_new,
                } => {
                    let body = self.rapier.bodies.get_mut(body);
                    if let Some(body) = body.filter(|body| is_new || !body.is_sleeping()) {
                        body.apply_impulse_at_point(impulse_ns, point, is_new);
                    }
                }
            }
        }
    }

    /// Whether something so near can push the character or be pushed by it: another character or a loose body.
    pub(crate) fn has_company(&self, entity: EntityId, reach_m: Real) -> bool {
        let Some(character) = self.characters.get(&entity) else {
            return false;
        };
        let is_company = |_: ColliderHandle, collider: &Collider| {
            let other = Tag::of(collider).entity;
            let body = collider
                .parent()
                .and_then(|body| self.rapier.bodies.get(body));
            other != entity
                && !collider.is_sensor()
                && (body.is_some_and(RigidBody::is_dynamic) || self.characters.contains_key(&other))
        };
        let filter = rapier3d_f64::prelude::QueryFilter::new().predicate(&is_company);
        let bounds =
            rapier3d_f64::prelude::Shape::compute_aabb(&character.capsule(), &character.pose());
        let bodies = self.rapier.query_pipeline_with_filter(filter);
        bodies
            .intersect_aabb_conservative(bounds.loosened(reach_m))
            .next()
            .is_some()
    }

    pub(crate) fn add_character(
        &mut self,
        entity: EntityId,
        character: &CharacterMovement,
        layers: &Layers,
        transform: &Transform,
        (velocity_mps, is_crouching): (Vec3, bool),
    ) {
        let position = transform.position;
        let rotation = transform.rotation.normalize();
        let body = RigidBodyBuilder::kinematic_position_based()
            .pose(pose(position, rotation))
            .can_sleep(false);
        let capsule = capsule_of(character, is_crouching, transform.scale);
        let tag = Tag {
            entity,
            surface: SurfaceType::Character,
        };
        let groups = groups_of(layers, Layers::CHARACTER, false);
        let collider = ColliderBuilder::new(rapier3d_f64::prelude::SharedShape::new(capsule))
            .position(Pose::from_translation(rise_of(&capsule)))
            .user_data(tag.to_bits())
            .collision_groups(groups);
        let (body, collider) = self.rapier.insert(body, collider);
        let character = Character {
            body,
            collider,
            movement: character.clone(),
            scale: transform.scale,
            position,
            rotation,
            velocity_mps,
            is_crouching,
            presence: Presence::Walks,
            pushed: Vector::ZERO,
            stands_on: None,
            collides_with: groups.filter,
        };
        self.characters.insert(entity, character);
        self.show_to_queries(collider);
    }

    pub(crate) fn remove_character(&mut self, entity: EntityId) {
        if let Some(character) = self.characters.remove(&entity) {
            self.rapier.remove_body(character.body);
        }
    }

    pub(crate) fn teleport_character(
        &mut self,
        entity: EntityId,
        position: WorldPosition,
        rotation: Quat,
    ) {
        self.edit_character(entity, |character| {
            character.position = position;
            character.rotation = rotation;
            character.velocity_mps = Vec3::ZERO;
        });
    }

    /// Shows the rest of the world where the character is and how tall.
    fn refresh_character(&mut self, entity: EntityId) {
        let character = &self.characters[&entity];
        let capsule = character.capsule();
        let collider = character.collider;
        let place = pose(character.position, character.rotation);
        let is_there = !matches!(character.presence, Presence::Fallen | Presence::OutOfSight);
        let body = &mut self.rapier.bodies[character.body];
        body.set_position(place, true);
        // The rounding of a turn can keep it from ever falling asleep.
        body.set_enabled(is_there);
        let shown = &mut self.rapier.colliders[collider];
        let is_same = |shape: &Capsule| {
            shape.radius == capsule.radius && shape.half_height() == capsule.half_height()
        };
        if !shown.shape().as_capsule().is_some_and(is_same) {
            shown.set_shape(rapier3d_f64::prelude::SharedShape::new(capsule));
            shown.set_position_wrt_parent(Pose::from_translation(rise_of(&capsule)));
        }
        if shown.is_enabled() != is_there {
            shown.set_enabled(is_there);
        }
        let collides_with = if character.presence == Presence::Walks {
            character.collides_with
        } else {
            Group::NONE
        };
        if shown.collision_groups().filter != collides_with {
            let groups = shown.collision_groups();
            shown.set_collision_groups(InteractionGroups {
                filter: collides_with,
                ..groups
            });
        }
        if is_there {
            self.show_to_queries(collider);
        }
    }

    /// Whoever leads it along its way writes the Transform.
    pub(crate) fn follow_out_of_sight(&mut self, entity: EntityId, transform: &Transform) {
        let Some(character) = self.characters.get_mut(&entity) else {
            return;
        };
        character.position = transform.position;
        character.rotation = transform.rotation.normalize();
        character.velocity_mps = Vec3::ZERO;
        character.pushed = Vector::ZERO;
        character.stands_on = None;
        if character.presence != Presence::OutOfSight {
            character.presence = Presence::OutOfSight;
            self.refresh_character(entity);
        }
    }

    /// Puts a character that went without physics on the ground that is there. The way it went is about as high.
    pub(crate) fn land_character(&mut self, entity: EntityId, layers: &Layers) {
        /// Up to its hips the ground can only be the floor that it walks on.
        const HIP_M: Real = 0.9;
        const ANYWHERE_M: Real = 50.0;
        let find_ground = |reach_m: Real| {
            let start = self.characters.get(&entity)?.feet() + Vector::Y * reach_m;
            let ray = Ray::new(start, -Vector::Y);
            self.obstacles(entity, layers).ask(|bodies| {
                let (_, below_m) = bodies.cast_ray(&ray, 2.0 * reach_m, true)?;
                Some(start - Vector::Y * below_m)
            })
        };
        let ground = find_ground(HIP_M).or_else(|| find_ground(ANYWHERE_M));
        self.edit_character(entity, |character| {
            character.presence = Presence::Walks;
            character.position = ground.map_or(character.position, position_of);
        });
    }

    pub(crate) fn edit_character(&mut self, entity: EntityId, edit: impl FnOnce(&mut Character)) {
        if let Some(character) = self.characters.get_mut(&entity) {
            edit(character);
            self.refresh_character(entity);
        }
    }

    fn obstacles<'a>(&'a self, entity: EntityId, layers: &Layers) -> Obstacles<'a> {
        Obstacles {
            simulation: self,
            // A character stands on the default layer whatever the project's table says.
            layers: layers.collisions_of(Layers::CHARACTER) | LayerMask::of(Layers::DEFAULT),
            entity,
            meets_characters: self.characters[&entity].movement.collides_with_characters,
            left_out: None,
        }
    }

    pub(crate) fn has_dynamic_bodies(&self) -> bool {
        let mut bodies = self.rapier.bodies.iter();
        bodies.any(|(_, body)| body.is_dynamic())
    }

    /// Dynamic bodies that the step moved into the character: both give way as their masses say, and lose the speed
    /// at which they met.
    pub(crate) fn meet_bodies(&mut self, entity: EntityId, layers: &Layers, delta_sec: f32) {
        const PARTED_PER_TICK: Real = 0.2;
        const FASTEST_PARTING_MPS: Real = 1.0;
        let character = &self.characters[&entity];
        let capsule = character.capsule();
        let place = character.pose();
        let own_mass = Real::from(character.movement.character_mass_kg);
        let own_velocity = vector(character.velocity_mps);
        let mut met = Vec::new();
        self.obstacles(entity, layers).ask(|mut bodies| {
            bodies.filter.flags |= QueryFilterFlags::ONLY_DYNAMIC;
            let bounds = rapier3d_f64::prelude::Shape::compute_aabb(&capsule, &place);
            for (_, collider) in bodies.intersect_aabb_conservative(bounds) {
                let (there, shape) = (collider.position(), collider.shape());
                let contact = parry::query::contact(&place, &capsule, there, shape, 0.0);
                if let (Ok(Some(contact)), Some(body)) = (contact, collider.parent()) {
                    met.push((body, contact.point2, -contact.normal1, -contact.dist));
                }
            }
        });
        let mut pushed = Vector::ZERO;
        for (body, point, into, depth_m) in met {
            let body = &mut self.rapier.bodies[body];
            let shared_mass = body.mass() * own_mass / (body.mass() + own_mass);
            let own_share = shared_mass / own_mass;
            pushed += into * (depth_m * own_share);
            let left_m = depth_m * (1.0 - own_share);
            let parting_mps = left_m * PARTED_PER_TICK / Real::from(delta_sec);
            let closing_mps = (body.velocity_at_point(point) - own_velocity).dot(into);
            let lost_mps = closing_mps + parting_mps.min(FASTEST_PARTING_MPS);
            if lost_mps > 0.0 {
                body.apply_impulse_at_point(-into * (lost_mps * shared_mass), point, true);
            }
        }
        if let Some(character) = self.characters.get_mut(&entity) {
            character.pushed += pushed;
        }
    }
}

impl<'a> Walk<'a> {
    pub fn finish(self) -> Walked {
        Walked {
            entity: self.entity,
            character: self.character,
            pushes: self.pushes,
        }
    }

    fn obstacles(&self) -> Obstacles<'a> {
        self.simulation.obstacles(self.entity, self.layers)
    }

    /// What holds the character up from below, the flattest if it touches several things.
    ///
    /// The rim of a step is flat ground only for feet that were on the ground: out of the air it is no foothold.
    pub fn find_ground(&self, was_on_ground: bool) -> Option<Ground> {
        let character = &self.character;
        let capsule = character.capsule();
        let place = character.pose();
        let feet = character.feet();
        /// By how much, or a bumpy slope would count as a ditch.
        const FLATTER_TOGETHER: Real = 0.02;
        let steepest = slope_limit_rad(&character.movement).cos();
        let mut best: Option<(Real, Ground)> = None;
        let mut normals = Vec::new();
        self.obstacles().ask(|bodies| {
            let bounds = rapier3d_f64::prelude::Shape::compute_aabb(&capsule, &place);
            let mut manifolds = Vec::new();
            for (handle, collider) in bodies.intersect_aabb_conservative(bounds.loosened(TOUCH_M)) {
                manifolds.clear();
                let to_collider = place.inv_mul(collider.position());
                let shape = collider.shape();
                let dispatcher = rapier3d_f64::parry::query::DefaultQueryDispatcher;
                let checked = PersistentQueryDispatcher::<(), ()>::contact_manifolds(
                    &dispatcher,
                    &to_collider,
                    &capsule,
                    shape,
                    TOUCH_M,
                    &mut manifolds,
                    &mut None,
                );
                if checked.is_err() {
                    continue;
                }
                for manifold in &manifolds {
                    let normal = -(place.rotation * manifold.local_n1);
                    for contact in &manifold.points {
                        let point = *collider.position() * contact.local_p2;
                        let is_below = point.y - feet.y < capsule.radius && normal.y > 1e-3;
                        if contact.dist > TOUCH_M {
                            continue;
                        }
                        if normal.y > -1e-3 {
                            normals.push(normal);
                        }
                        if !is_below {
                            continue;
                        }
                        let is_flat = normal.y >= steepest
                            || was_on_ground && is_edge_flat(collider, point, normal, steepest);
                        let rank = normal.y + if is_flat { 1.0 } else { 0.0 };
                        if best.is_none_or(|(other, _)| rank > other) {
                            let ground = Ground {
                                collider: handle,
                                point,
                                surface: Tag::of(collider).surface,
                                is_steep: !is_flat,
                                is_wedged: false,
                            };
                            best = Some((rank, ground));
                        }
                    }
                }
            }
        });
        let (_, ground) = best?;
        let flattest = normals.iter().map(|normal| normal.y).fold(0.0, Real::max);
        let flatness = flatness_of(&normals);
        let is_wedged = flatness >= steepest && flatness > flattest + FLATTER_TOGETHER;
        Some(Ground {
            is_steep: ground.is_steep && !is_wedged,
            is_wedged,
            ..ground
        })
    }

    /// How far the last step moved what was at that point of the ground before it: a lift, a turning platform, a boat.
    pub fn travel_of(&self, ground: &Ground, delta_sec: f32) -> Vector {
        let collider = &self.simulation.rapier.colliders[ground.collider];
        let body = collider
            .parent()
            .map(|body| &self.simulation.rapier.bodies[body]);
        let Some(body) = body.filter(|body| !body.is_fixed() && !body.is_sleeping()) else {
            return Vector::ZERO;
        };
        let moved = body.linvel() * Real::from(delta_sec);
        let turned =
            rapier3d_f64::math::Rotation::from_scaled_axis(body.angvel() * Real::from(delta_sec));
        let arm = ground.point - (body.center_of_mass() - moved);
        moved + turned * arm - arm
    }

    pub fn is_loose(&self, ground: &Ground) -> bool {
        let body = self.simulation.rapier.colliders[ground.collider].parent();
        body.is_some_and(|body| self.simulation.rapier.bodies[body].is_dynamic())
    }

    /// Whether the character stands on the rim of something with nothing under its middle and does not walk back onto it.
    pub fn is_perched_on_edge(&self, ground: &Ground, direction: Vec3) -> bool {
        const SLACK_M: Real = 0.05;
        if ground.is_wedged {
            return false;
        }
        let character = &self.character;
        let movement = &character.movement;
        let to_contact = ground.point - character.feet();
        let to_contact = Vector::new(to_contact.x, 0.0, to_contact.z);
        if to_contact.length() <= movement.perch_radius_m.into()
            || vector(direction).dot(to_contact) > 0.0
        {
            return false;
        }
        let radius = character.capsule().radius;
        let gap_over = |flatness: Real| radius * (1.0 / flatness - 1.0) + SLACK_M;
        let flattest = slope_limit_rad(movement).cos();
        let start = character.feet() + Vector::Y * radius;
        let ray = Ray::new(start, -Vector::Y);
        // On a slope the middle of the round foot hangs over the ground, on flat ground it does not.
        let holds = self.obstacles().ask(|bodies| {
            let reach = radius + gap_over(flattest);
            let hit = bodies.cast_ray_and_get_normal(&ray, reach, true);
            hit.is_some_and(|(_, hit)| {
                hit.time_of_impact - radius <= gap_over(hit.normal.y.max(flattest))
            })
        });
        !holds
    }

    pub fn has_ground_below(&self, from_above_feet_m: Real, depth_m: Real) -> bool {
        let start = self.character.feet() + Vector::Y * from_above_feet_m;
        let ray = Ray::new(start, -Vector::Y);
        self.obstacles()
            .ask(|bodies| (bodies.cast_ray(&ray, from_above_feet_m + depth_m, true)).is_some())
    }

    pub fn has_room_to_stand(&self) -> bool {
        let character = &self.character;
        let standing = capsule_of(&character.movement, false, character.scale);
        let place = Pose::from_translation(character.feet() + rise_of(&standing));
        let slimmer = Capsule::new_y(standing.half_height(), standing.radius - GAP_M);
        self.obstacles().ask(|bodies| {
            let mut found = bodies.intersect_shape(place, &slimmer);
            found.next().is_none()
        })
    }

    /// Takes the character along with the ground it stands on, and to where others pushed it.
    pub fn carry_character(&mut self, ground: Option<&Ground>, travel: Vector) {
        let ground =
            ground.and_then(|ground| self.simulation.rapier.colliders[ground.collider].parent());
        let pushed = self.character.pushed;
        for (displacement, left_out) in [(travel, ground), (pushed, None)] {
            if displacement == Vector::ZERO {
                continue;
            }
            let character = &self.character;
            let obstacles = Obstacles {
                left_out,
                ..self.obstacles()
            };
            let moved = obstacles.ask(|bodies| {
                let slider = character.slider(bodies);
                slider.slide(character.pose().translation, displacement, None, |_| ())
            });
            self.character.position = position_of(self.character.feet() + moved);
        }
        self.character.pushed = Vector::ZERO;
    }

    /// Whether something that never moves stops the character right in front.
    pub fn is_way_closed(&self, direction: Vec3) -> bool {
        const LOOK_AHEAD_M: Real = 0.1;
        // Along a wall it still gets ahead, straight against one it does not.
        const LEAST_SHARE: Real = 0.25;
        let character = &self.character;
        let footing = Footing {
            step_up_m: character.movement.max_step_height_m.into(),
            step_down_m: character.movement.stick_to_floor_step_down_m.into(),
        };
        let mut may_move = false;
        let note = |hit: &Hit| {
            let hit = &self.simulation.rapier.colliders[hit.collider];
            let body = hit
                .parent()
                .and_then(|body| self.simulation.rapier.bodies.get(body));
            may_move |= body.is_some_and(|body| !body.is_fixed())
                || self
                    .simulation
                    .characters
                    .contains_key(&Tag::of(hit).entity);
        };
        let ahead = vector(direction);
        let moved = self.obstacles().ask(|bodies| {
            let start = character.pose().translation;
            (character.slider(bodies)).slide(start, ahead * LOOK_AHEAD_M, Some(footing), note)
        });
        !may_move && moved.dot(ahead) < LEAST_SHARE * LOOK_AHEAD_M
    }

    /// How far it can go before its chest meets something upright, straight ahead, that never moves.
    pub fn wall_ahead_m(&self, direction: Vec3, reach_m: f32) -> Option<f32> {
        const CHEST_SHARE_OF_HEIGHT: Real = 0.7;
        // From a wall that it meets at a slant it slides off.
        const MAX_SLANT_COS: Real = 0.86;
        let character = &self.character;
        let radius_m = character.capsule().radius;
        let height_m = 2.0 * rise_of(&character.capsule()).y;
        let ahead = vector(direction);
        let chest = character.feet() + Vector::Y * (CHEST_SHARE_OF_HEIGHT * height_m);
        let ray = Ray::new(chest, ahead);
        let reach_m = Real::from(reach_m) + radius_m;
        let (collider, hit) = self
            .obstacles()
            .ask(|bodies| bodies.cast_ray_and_get_normal(&ray, reach_m, true))?;
        let hit_collider = &self.simulation.rapier.colliders[collider];
        let body = hit_collider
            .parent()
            .and_then(|body| self.simulation.rapier.bodies.get(body));
        let is_wall =
            -hit.normal.dot(ahead) > MAX_SLANT_COS && body.is_none_or(RigidBody::is_fixed);
        is_wall.then(|| (hit.time_of_impact - radius_m - GAP_M).max(0.0) as f32)
    }

    /// Moves as far as the world allows. Bodies and characters in the way get pushed.
    pub fn slide_character(&mut self, slide: &Slide, delta_sec: f32) {
        let character = &self.character;
        let movement = &character.movement;
        let step_up_m = if slide.climbs_steps {
            movement.max_step_height_m
        } else {
            0.0
        };
        let footing = (slide.has_support && !slide.leaves_ground).then(|| Footing {
            step_up_m: step_up_m.into(),
            step_down_m: movement.stick_to_floor_step_down_m.into(),
        });
        let mut bumps: Vec<Bump> = Vec::new();
        let moved = self.obstacles().ask(|bodies| {
            let note = |hit: &Hit| {
                let into = -Vector::new(hit.normal.x, 0.0, hit.normal.z);
                let direction = into.normalize_or_zero();
                let remaining_m = hit.remaining.dot(direction);
                let is_new = bumps.iter().all(|bump| bump.collider != hit.collider);
                // Something under the feet is stood on, not pushed.
                if is_new && remaining_m > 0.0 && into.length() > 0.5 {
                    bumps.push(Bump {
                        collider: hit.collider,
                        point: hit.point,
                        direction,
                        remaining_m,
                        wanted_m: slide.displacement_m.dot(direction),
                    });
                }
            };
            let start = character.pose().translation;
            (character.slider(bodies)).slide(start, slide.displacement_m, footing, note)
        });
        for bump in bumps {
            let push = self.push(&bump, delta_sec);
            self.pushes.extend(push);
        }
        self.character.position = position_of(self.character.feet() + moved);
    }

    fn push(&self, bump: &Bump, delta_sec: f32) -> Option<Push> {
        let hit = &self.simulation.rapier.colliders[bump.collider];
        let entity = Tag::of(hit).entity;
        let other = self.simulation.characters.get(&entity);
        if other.is_some_and(|other| other.collider == bump.collider) {
            let way = bump.direction * bump.remaining_m;
            return Some(Push::OnCharacter(entity, way));
        }
        let movement = &self.character.movement;
        let handle = hit.parent()?;
        let body = self.simulation.rapier.bodies.get(handle);
        let body = body.filter(|body| body.is_dynamic())?;
        let delta_sec = Real::from(delta_sec);
        let speed_into =
            bump.wanted_m / delta_sec - body.velocity_at_point(bump.point).dot(bump.direction);
        let own_mass = Real::from(movement.character_mass_kg);
        let shared_mass = body.mass() * own_mass / (body.mass() + own_mass);
        let strongest = Real::from(movement.max_push_strength_n) * delta_sec;
        let impulse = (speed_into * shared_mass).clamp(0.0, strongest);
        (impulse > 0.0).then(|| Push::OnBody {
            body: handle,
            impulse_ns: bump.direction * impulse,
            point: bump.point,
        })
    }

    /// Its weight on what it stands on. A body wakes when a character steps onto it, then sleeps under it.
    pub fn weigh_on(&mut self, ground: Option<&Ground>, weight_ns: Vector) {
        let rapier = &self.simulation.rapier;
        let handle = ground.and_then(|ground| rapier.colliders[ground.collider].parent());
        let is_new = self.character.stands_on != handle;
        self.character.stands_on = handle;
        let is_dynamic = |handle: &RigidBodyHandle| {
            let body = rapier.bodies.get(*handle);
            body.is_some_and(RigidBody::is_dynamic)
        };
        if let (Some(ground), Some(body)) = (ground, handle.filter(is_dynamic)) {
            self.pushes.push(Push::Weight {
                body,
                impulse_ns: weight_ns,
                point: ground.point,
                is_new,
            });
        }
    }
}
