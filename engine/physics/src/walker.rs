//! The capsule of a character in the physics world: what it stands on, how far it gets and what it pushes.

use plana_core::math::{Quat, Vec3, WorldPosition};
use plana_world::entity::EntityId;
use rapier3d_f64::control::{CharacterAutostep, CharacterLength, KinematicCharacterController};
use rapier3d_f64::parry::bounding_volume::BoundingVolume;
use rapier3d_f64::parry::query::PersistentQueryDispatcher;
use rapier3d_f64::prelude::{
    Capsule, Collider, ColliderBuilder, ColliderHandle, Pose, QueryPipeline, Ray, Real,
    RigidBodyBuilder, RigidBodyHandle, RigidBodySet, Vector,
};

use crate::bodies::{Simulation, groups_of};
use crate::character::CharacterController;
use crate::convert::{point, pose, position_of, vector};
use crate::layers::{LayerMask, Layers};
use crate::surface::SurfaceType;
use crate::tag::Tag;

/// Between the capsule and what it touches; the feet are drawn on the ground all the same.
const GAP_M: Real = 0.02;
const TOUCH_M: Real = GAP_M + 0.01;
/// How much ground a step must have for the capsule to climb it.
const MIN_STEP_WIDTH_M: Real = 0.15;

#[derive(Clone)]
pub(crate) struct Character {
    pub body: RigidBodyHandle,
    pub collider: ColliderHandle,
    pub controller: CharacterController,
    /// The feet.
    pub position: WorldPosition,
    pub rotation: Quat,
    /// What it asked for last, whether or not something stopped it.
    pub velocity_mps: Vec3,
    pub is_crouching: bool,
    /// Whether it is there to bump into; a ragdoll or another system may move the entity instead.
    pub is_present: bool,
    /// How far others pushed it since its last move.
    pushed: Vector,
    stands_on: Option<RigidBodyHandle>,
}

#[derive(Clone, Copy, Debug)]
pub(crate) struct Ground {
    collider: ColliderHandle,
    point: Vector,
    pub surface: SurfaceType,
    pub is_steep: bool,
}

/// How a character moves in one tick.
#[derive(Clone, Copy, Debug)]
pub(crate) struct Slide {
    pub way_m: Vector,
    /// Stands, not only on its way down to the next stair.
    pub is_touching: bool,
    /// On its feet it climbs steps and follows the ground down; else it slips off every edge.
    pub has_support: bool,
    pub leaves_ground: bool,
}

fn capsule_of(controller: &CharacterController, is_crouching: bool) -> Capsule {
    let half_height = if is_crouching {
        controller.crouch_cylinder_half_height_m
    } else {
        controller.standing_cylinder_half_height_m
    };
    Capsule::new_y(half_height.into(), controller.capsule_radius_m.into())
}

/// From the feet to the middle of the capsule.
fn rise_of(capsule: &Capsule) -> Vector {
    Vector::Y * (capsule.half_height() + capsule.radius + GAP_M)
}

fn slope_limit_rad(controller: &CharacterController) -> Real {
    Real::from(controller.max_slope_angle_deg.0).to_radians()
}

impl Character {
    pub fn is_standing(&self) -> bool {
        self.stands_on.is_some()
    }

    fn capsule(&self) -> Capsule {
        capsule_of(&self.controller, self.is_crouching)
    }

    fn feet(&self) -> Vector {
        point(self.position)
    }

    fn pose(&self) -> Pose {
        Pose::from_translation(self.feet() + rise_of(&self.capsule()))
    }

    /// Of the ground below the round foot when it is rolled over an edge.
    fn is_edge_flat(&self, ground: &Collider, contact: Vector, normal: Vector) -> bool {
        const ABOVE_M: Real = 0.05;
        const INWARD_M: Real = 0.01;
        let outward = Vector::new(normal.x, 0.0, normal.z).normalize_or_zero();
        let above = Ray::new(
            contact + Vector::Y * ABOVE_M - outward * INWARD_M,
            -Vector::Y,
        );
        let shape = ground.shape();
        shape
            .cast_ray_and_get_normal(ground.position(), &above, ABOVE_M * 2.0, true)
            .is_some_and(|hit| hit.normal.y >= slope_limit_rad(&self.controller).cos())
    }
}

/// What a character may bump into.
struct Obstacles<'a> {
    simulation: &'a Simulation,
    layers: LayerMask,
    entity: EntityId,
    left_out: Option<RigidBodyHandle>,
}

impl Obstacles<'_> {
    fn blocks(&self, collider: &Collider) -> bool {
        let entity = Tag::of(collider).entity;
        if collider.is_sensor()
            || !collider.is_enabled()
            || entity == self.entity
            || collider.parent() == self.left_out
        {
            return false;
        }
        let characters = &self.simulation.characters;
        if let Some(other) = characters.get(&entity).filter(|other| {
            self.simulation.rapier.colliders[other.collider].user_data == collider.user_data
        }) {
            return other.controller.collides_with_characters
                && characters[&self.entity].controller.collides_with_characters;
        }
        let layer = LayerMask(collider.collision_groups().memberships.bits());
        self.layers.overlaps(layer)
    }

    fn ask<T>(&self, question: impl FnOnce(QueryPipeline) -> T) -> T {
        let blocks = |_: ColliderHandle, collider: &Collider| self.blocks(collider);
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
    asked_m: Real,
    remaining_m: Real,
}

impl Simulation {
    pub(crate) fn add_character(
        &mut self,
        entity: EntityId,
        character: &CharacterController,
        layers: &Layers,
        (position, rotation): (WorldPosition, Quat),
        (velocity_mps, is_crouching): (Vec3, bool),
    ) {
        let body = RigidBodyBuilder::kinematic_position_based()
            .pose(pose(position, rotation))
            .can_sleep(false);
        let capsule = capsule_of(character, is_crouching);
        let tag = Tag {
            entity,
            surface: SurfaceType::Character,
        };
        let collider = ColliderBuilder::new(rapier3d_f64::prelude::SharedShape::new(capsule))
            .position(Pose::from_translation(rise_of(&capsule)))
            .user_data(tag.to_bits())
            .collision_groups(groups_of(layers, Layers::CHARACTER, false));
        let (body, collider) = self.rapier.insert(body, collider);
        let character = Character {
            body,
            collider,
            controller: character.clone(),
            position,
            rotation,
            velocity_mps,
            is_crouching,
            is_present: true,
            pushed: Vector::ZERO,
            stands_on: None,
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
        self.rapier.bodies[character.body].set_position(place, true);
        let shown = &mut self.rapier.colliders[collider];
        let is_same = |shape: &Capsule| {
            shape.radius == capsule.radius && shape.half_height() == capsule.half_height()
        };
        if !shown.shape().as_capsule().is_some_and(is_same) {
            shown.set_shape(rapier3d_f64::prelude::SharedShape::new(capsule));
            shown.set_position_wrt_parent(Pose::from_translation(rise_of(&capsule)));
        }
        if shown.is_enabled() != character.is_present {
            shown.set_enabled(character.is_present);
        }
        if character.is_present {
            self.show_to_queries(collider);
        }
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
            left_out: None,
        }
    }

    /// What holds the character up from below, the flattest if it touches several things.
    ///
    /// The rim of a step is flat ground only for feet that were on the ground: out of the air it is no foothold.
    pub(crate) fn find_ground(
        &self,
        entity: EntityId,
        was_on_ground: bool,
        layers: &Layers,
    ) -> Option<Ground> {
        let character = &self.characters[&entity];
        let capsule = character.capsule();
        let place = character.pose();
        let feet = character.feet();
        let steepest = slope_limit_rad(&character.controller).cos();
        let mut best: Option<(Real, Ground)> = None;
        self.obstacles(entity, layers).ask(|bodies| {
            let bounds = rapier3d_f64::prelude::Shape::compute_aabb(&capsule, &place);
            let mut manifolds = Vec::new();
            for (handle, collider) in bodies.intersect_aabb_conservative(bounds.loosened(TOUCH_M)) {
                manifolds.clear();
                let to_collider = place.inv_mul(collider.position());
                let shape = collider.shape();
                let dispatcher = rapier3d_f64::parry::query::DefaultQueryDispatcher;
                let asked = PersistentQueryDispatcher::<(), ()>::contact_manifolds(
                    &dispatcher,
                    &to_collider,
                    &capsule,
                    shape,
                    TOUCH_M,
                    &mut manifolds,
                    &mut None,
                );
                if asked.is_err() {
                    continue;
                }
                for manifold in &manifolds {
                    let normal = -(place.rotation * manifold.local_n1);
                    for contact in &manifold.points {
                        let point = *collider.position() * contact.local_p2;
                        let is_below = point.y - feet.y < capsule.radius && normal.y > 1e-3;
                        if contact.dist > TOUCH_M || !is_below {
                            continue;
                        }
                        let is_flat = normal.y >= steepest
                            || was_on_ground && character.is_edge_flat(collider, point, normal);
                        let rank = normal.y + if is_flat { 1.0 } else { 0.0 };
                        if best.is_none_or(|(other, _)| rank > other) {
                            let ground = Ground {
                                collider: handle,
                                point,
                                surface: Tag::of(collider).surface,
                                is_steep: !is_flat,
                            };
                            best = Some((rank, ground));
                        }
                    }
                }
            }
        });
        best.map(|(_, ground)| ground)
    }

    /// How far the last step moved what was at that point of the ground before it: a lift, a turning platform, a boat.
    pub(crate) fn travel_of(&self, ground: &Ground, delta_sec: f32) -> Vector {
        let collider = &self.rapier.colliders[ground.collider];
        let body = collider.parent().map(|body| &self.rapier.bodies[body]);
        let Some(body) = body.filter(|body| !body.is_fixed() && !body.is_sleeping()) else {
            return Vector::ZERO;
        };
        let moved = body.linvel() * Real::from(delta_sec);
        let turned =
            rapier3d_f64::math::Rotation::from_scaled_axis(body.angvel() * Real::from(delta_sec));
        let arm = ground.point - (body.center_of_mass() - moved);
        moved + turned * arm - arm
    }

    /// Whether the character stands on the rim of something with nothing under its middle and does not walk back onto it.
    pub(crate) fn is_perched_on_edge(
        &self,
        entity: EntityId,
        ground: &Ground,
        direction: Vec3,
        layers: &Layers,
    ) -> bool {
        const SLACK_M: Real = 0.05;
        let character = &self.characters[&entity];
        let controller = &character.controller;
        let to_contact = ground.point - character.feet();
        let to_contact = Vector::new(to_contact.x, 0.0, to_contact.z);
        if to_contact.length() <= controller.perch_radius_m.into()
            || vector(direction).dot(to_contact) > 0.0
        {
            return false;
        }
        let radius = Real::from(controller.capsule_radius_m);
        let gap_over = |flatness: Real| radius * (1.0 / flatness - 1.0) + SLACK_M;
        let flattest = slope_limit_rad(controller).cos();
        let start = character.feet() + Vector::Y * radius;
        let ray = Ray::new(start, -Vector::Y);
        // On a slope the middle of the round foot hangs over the ground, on flat ground it does not.
        let holds = self.obstacles(entity, layers).ask(|bodies| {
            let reach = radius + gap_over(flattest);
            let hit = bodies.cast_ray_and_get_normal(&ray, reach, true);
            hit.is_some_and(|(_, hit)| {
                hit.time_of_impact - radius <= gap_over(hit.normal.y.max(flattest))
            })
        });
        !holds
    }

    pub(crate) fn has_ground_below(
        &self,
        entity: EntityId,
        from_above_feet_m: Real,
        depth_m: Real,
        layers: &Layers,
    ) -> bool {
        let start = self.characters[&entity].feet() + Vector::Y * from_above_feet_m;
        let ray = Ray::new(start, -Vector::Y);
        self.obstacles(entity, layers)
            .ask(|bodies| (bodies.cast_ray(&ray, from_above_feet_m + depth_m, true)).is_some())
    }

    pub(crate) fn has_room_to_stand(&self, entity: EntityId, layers: &Layers) -> bool {
        let character = &self.characters[&entity];
        let standing = capsule_of(&character.controller, false);
        let place = Pose::from_translation(character.feet() + rise_of(&standing));
        let slimmer = Capsule::new_y(standing.half_height(), standing.radius - GAP_M);
        self.obstacles(entity, layers).ask(|bodies| {
            let mut found = bodies.intersect_shape(place, &slimmer);
            found.next().is_none()
        })
    }

    /// Takes the character along with the ground it stands on, and to where others pushed it.
    pub(crate) fn carry_character(
        &mut self,
        entity: EntityId,
        ground: Option<&Ground>,
        travel: Vector,
        layers: &Layers,
    ) {
        let character = &self.characters[&entity];
        let way = travel + character.pushed;
        if way == Vector::ZERO {
            return;
        }
        let ground = ground.and_then(|ground| self.rapier.colliders[ground.collider].parent());
        let obstacles = Obstacles {
            left_out: ground,
            ..self.obstacles(entity, layers)
        };
        let mover = KinematicCharacterController {
            snap_to_ground: None,
            ..mover_of(character)
        };
        let moved = obstacles.ask(|bodies| {
            let (capsule, place) = (character.capsule(), character.pose());
            mover.move_shape(1.0, &standing_still(bodies), &capsule, &place, way, |_| ())
        });
        if let Some(character) = self.characters.get_mut(&entity) {
            character.pushed = Vector::ZERO;
            character.position = position_of(character.feet() + moved.translation);
        }
    }

    /// Moves as far as the world allows. Bodies and characters in the way get pushed.
    pub(crate) fn slide_character(
        &mut self,
        entity: EntityId,
        slide: &Slide,
        layers: &Layers,
        delta_sec: f32,
    ) {
        let character = &self.characters[&entity];
        let mut mover = mover_of(character);
        if slide.has_support && !slide.leaves_ground {
            // Who stands would slip back off the edge of a step before being over it. Who is over the drop has to slip.
            mover.min_slope_slide_angle = if slide.is_touching {
                std::f64::consts::FRAC_PI_2
            } else {
                0.0
            };
            mover.autostep = Some(CharacterAutostep {
                max_height: CharacterLength::Absolute(
                    character.controller.max_step_height_m.into(),
                ),
                min_width: CharacterLength::Absolute(MIN_STEP_WIDTH_M),
                include_dynamic_bodies: true,
            });
        } else {
            mover.snap_to_ground = None;
            mover.min_slope_slide_angle = 0.0;
        }
        let mut bumps: Vec<Bump> = Vec::new();
        let moved = self.obstacles(entity, layers).ask(|bodies| {
            let (capsule, place) = (character.capsule(), character.pose());
            let note = |hit: rapier3d_f64::control::CharacterCollision| {
                let into = -Vector::new(hit.hit.normal1.x, 0.0, hit.hit.normal1.z);
                let direction = into.normalize_or_zero();
                let remaining_m = hit.translation_remaining.dot(direction);
                let is_new = bumps.iter().all(|bump| bump.collider != hit.handle);
                // Something under the feet is stood on, not pushed.
                if is_new && remaining_m > 0.0 && into.length() > 0.5 {
                    bumps.push(Bump {
                        collider: hit.handle,
                        point: hit.hit.witness1,
                        direction,
                        remaining_m,
                        asked_m: slide.way_m.dot(direction),
                    });
                }
            };
            let bodies = standing_still(bodies);
            mover.move_shape(
                delta_sec.into(),
                &bodies,
                &capsule,
                &place,
                slide.way_m,
                note,
            )
        });
        let mut moved = moved.translation;
        if slide.has_support
            && !slide.leaves_ground
            && is_only_nudged(moved, slide.way_m, character)
        {
            moved.y = 0.0;
        }
        for bump in bumps {
            self.push(entity, &bump, delta_sec);
        }
        if let Some(character) = self.characters.get_mut(&entity) {
            character.position = position_of(character.feet() + moved);
        }
        self.refresh_character(entity);
    }

    fn push(&mut self, entity: EntityId, bump: &Bump, delta_sec: f32) {
        let hit = &self.rapier.colliders[bump.collider];
        let other = Tag::of(hit).entity;
        let is_character = |other: &&mut Character| other.collider == bump.collider;
        if let Some(other) = self.characters.get_mut(&other).filter(is_character) {
            other.pushed += bump.direction * bump.remaining_m;
            return;
        }
        let controller = &self.characters[&entity].controller;
        let body = hit
            .parent()
            .and_then(|body| self.rapier.bodies.get_mut(body));
        let Some(body) = body.filter(|body| body.is_dynamic()) else {
            return;
        };
        let delta_sec = Real::from(delta_sec);
        let speed_into =
            bump.asked_m / delta_sec - body.velocity_at_point(bump.point).dot(bump.direction);
        let own_mass = Real::from(controller.character_mass_kg);
        let shared_mass = body.mass() * own_mass / (body.mass() + own_mass);
        let strongest = Real::from(controller.max_push_strength_n) * delta_sec;
        let impulse = (speed_into * shared_mass).clamp(0.0, strongest);
        if impulse > 0.0 {
            body.apply_impulse_at_point(bump.direction * impulse, bump.point, true);
        }
    }

    /// Its weight on what it stands on. A body wakes when a character steps onto it, then sleeps under it.
    pub(crate) fn weigh_on(
        &mut self,
        entity: EntityId,
        ground: Option<&Ground>,
        weight_ns: Vector,
    ) {
        let body = ground.and_then(|ground| self.rapier.colliders[ground.collider].parent());
        let Some(character) = self.characters.get_mut(&entity) else {
            return;
        };
        let is_new = character.stands_on != body;
        character.stands_on = body;
        let body = body.and_then(|body| self.rapier.bodies.get_mut(body));
        if let (Some(ground), Some(body)) = (ground, body.filter(|body| body.is_dynamic()))
            && (is_new || !body.is_sleeping())
        {
            body.apply_impulse_at_point(weight_ns, ground.point, is_new);
        }
    }
}

/// Rapier's controller moves a little off what it hits. Against a slope too steep to climb that adds up to a rise.
fn is_only_nudged(moved: Vector, way: Vector, character: &Character) -> bool {
    const MAX_NUDGE_M: Real = 1e-3;
    let direction = Vector::new(way.x, 0.0, way.z).normalize_or_zero();
    let steepest_rise =
        moved.dot(direction).max(0.0) * slope_limit_rad(&character.controller).tan();
    moved.y > steepest_rise * 1.01 && moved.y < MAX_NUDGE_M
}

fn mover_of(character: &Character) -> KinematicCharacterController {
    let controller = &character.controller;
    KinematicCharacterController {
        offset: CharacterLength::Absolute(GAP_M),
        max_slope_climb_angle: slope_limit_rad(controller),
        min_slope_slide_angle: slope_limit_rad(controller),
        snap_to_ground: Some(CharacterLength::Absolute(
            controller.stick_to_floor_step_down_m.into(),
        )),
        ..KinematicCharacterController::default()
    }
}

/// Rapier's controller adds the motion of a kinematic body only while something is in the way. Without the bodies it
/// adds none, and `carry_character` always does.
fn standing_still(bodies: QueryPipeline) -> QueryPipeline {
    static NO_BODIES: std::sync::LazyLock<RigidBodySet> =
        std::sync::LazyLock::new(RigidBodySet::new);
    QueryPipeline {
        bodies: &NO_BODIES,
        ..bodies
    }
}
