//! A character that walks: Rapier's kinematic controller with the engine's body and limits.

use crate::rapier::control::{CharacterAutostep, CharacterLength, KinematicCharacterController};
use crate::rapier::prelude::*;
use crate::starts::TICKS_PER_SEC;

pub const RADIUS_M: Real = 0.35;
pub const HALF_HEIGHT_M: Real = 0.55;
pub const STEP_UP_M: Real = 0.42;
const SNAP_TO_GROUND_M: Real = 0.45;
const MASS_KG: Real = 75.0;
const GAP_M: Real = 0.02;
/// Lifted this much before a move, and snapped back after it. With the feet exactly on a level floor, rounding decides
/// whether Rapier takes the floor for a slope to stand still on, and then the character stops for a tick.
const CLEAR_OF_FLOOR_M: Real = 1e-3;
const GRAVITY_SCALE: Real = 1.25;
const TICK_SEC: Real = 1.0 / TICKS_PER_SEC as Real;

pub struct Character {
    controller: KinematicCharacterController,
    shape: Capsule,
    /// The middle of the capsule.
    pub position: Vector,
    pub fall_speed: Real,
    pub grounded: bool,
    /// The moving floor under the feet, and where on it the character stands.
    standing_on: Option<(RigidBodyHandle, Vector)>,
}

impl Character {
    pub fn standing_at(feet: Vector) -> Self {
        Self {
            controller: KinematicCharacterController {
                offset: CharacterLength::Absolute(GAP_M),
                autostep: Some(CharacterAutostep {
                    max_height: CharacterLength::Absolute(STEP_UP_M),
                    min_width: CharacterLength::Absolute(0.15),
                    include_dynamic_bodies: false,
                }),
                max_slope_climb_angle: 45.0_f64.to_radians() as Real,
                min_slope_slide_angle: 45.0_f64.to_radians() as Real,
                snap_to_ground: Some(CharacterLength::Absolute(SNAP_TO_GROUND_M)),
                ..KinematicCharacterController::default()
            },
            shape: Capsule::new_y(HALF_HEIGHT_M, RADIUS_M),
            position: feet + Vector::Y * (HALF_HEIGHT_M + RADIUS_M + GAP_M),
            fall_speed: 0.0,
            grounded: true,
            standing_on: None,
        }
    }

    pub fn feet(&self) -> Vector {
        self.position - Vector::Y * (HALF_HEIGHT_M + RADIUS_M + GAP_M)
    }

    pub fn jump(&mut self, speed: Real) {
        self.fall_speed = -speed;
        self.grounded = false;
    }

    /// Moves by `velocity` along the ground, falls, climbs steps and pushes what is in the way.
    ///
    /// Comes after the step of the world. Before it, a lift on its way down still stands where the character has to go.
    pub fn step(&mut self, world: &mut PhysicsWorld, velocity: Vector) {
        self.ride(world);
        self.fall_speed = if self.grounded && self.fall_speed >= 0.0 {
            0.0
        } else {
            self.fall_speed - world.gravity.y * GRAVITY_SCALE * TICK_SEC
        };
        let desired = velocity * TICK_SEC - Vector::Y * (self.fall_speed * TICK_SEC);
        let mut controller = self.controller;
        if self.fall_speed < 0.0 {
            controller.snap_to_ground = None;
        } else if self.grounded {
            self.position += Vector::Y * CLEAR_OF_FLOOR_M;
        }
        let mut hits = Vec::new();
        let queries = queries(world, QueryFilter::default());
        let pose = Pose::from_translation(self.position);
        let moved = controller.move_shape(TICK_SEC, &queries, &self.shape, &pose, desired, |hit| hits.push(hit));
        self.position += moved.translation;
        if self.fall_speed < 0.0 && moved.translation.y < desired.y * 0.5 {
            self.fall_speed = 0.0;
        }
        self.grounded = moved.grounded;
        self.standing_on = self.moving_floor(&queries);

        let mut queries = world.broad_phase.as_query_pipeline_mut(
            world.narrow_phase.query_dispatcher(),
            &mut world.bodies,
            &mut world.colliders,
            QueryFilter::default(),
        );
        controller.solve_character_collision_impulses(TICK_SEC, &mut queries, &self.shape, MASS_KG, &hits);
    }

    /// Rapier's controller does not ride along by itself.
    fn ride(&mut self, world: &PhysicsWorld) {
        let Some((floor, place)) = self.standing_on else { return };
        let Some(body) = world.bodies.get(floor) else { return };
        let carried = body.position().transform_point(place) - self.position;
        let controller = KinematicCharacterController { snap_to_ground: None, autostep: None, ..self.controller };
        let queries = queries(world, QueryFilter::default().exclude_rigid_body(floor));
        let pose = Pose::from_translation(self.position);
        self.position += controller.move_shape(TICK_SEC, &queries, &self.shape, &pose, carried, |_| ()).translation;
    }

    fn moving_floor(&self, queries: &QueryPipeline) -> Option<(RigidBodyHandle, Vector)> {
        let ray = Ray::new(self.position, -Vector::Y);
        let reach = HALF_HEIGHT_M + RADIUS_M + 0.2;
        let (collider, _) = queries.cast_ray(&ray, reach, true).filter(|_| self.grounded)?;
        let body = queries.colliders[collider].parent()?;
        let pose = queries.bodies[body].position();
        queries.bodies[body].is_kinematic().then(|| (body, pose.inverse_transform_point(self.position)))
    }
}

fn queries<'a>(world: &'a PhysicsWorld, filter: QueryFilter<'a>) -> QueryPipeline<'a> {
    let dispatcher = world.narrow_phase.query_dispatcher();
    world.broad_phase.as_query_pipeline(dispatcher, &world.bodies, &world.colliders, filter)
}
