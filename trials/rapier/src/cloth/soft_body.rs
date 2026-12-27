//! The cloth on Rapier alone: a soft body from the triangles, pinned where it is sewn on, and a kinematic capsule for
//! every capsule of the skeleton.

use super::Vec3;
use super::drape::{Drape, PlacedCapsule};
use super::recording::Recording;
use crate::ragdoll::new_world;
use crate::rapier::prelude::*;

const MASS_KG: Real = 0.6;
/// How thick the cloth is. Rapier takes half the length of an edge, and the cloth then stands off from the legs.
const THICKNESS_M: Real = 0.006;
const AIR_DRAG_PER_SEC: Real = 1.0;

fn to_rapier(v: Vec3) -> Vector {
    Vector::new(Real::from(v.x), Real::from(v.y), Real::from(v.z))
}

fn pose_of(capsule: &PlacedCapsule, entity: Vector) -> Pose {
    let along = to_rapier(capsule.end - capsule.start).normalize_or(Vector::Y);
    let middle = to_rapier((capsule.start + capsule.end) * 0.5);
    Pose::from_parts(middle + entity, Rotation::from_rotation_arc(Vector::Y, along))
}

/// Where the cloth is at every tick, around the entity.
pub fn simulate(recording: &Recording) -> Vec<Vec<Vec3>> {
    let cloth = &recording.cloth;
    let drape = Drape::new(cloth);
    let start = drape.held(&recording.ticks[0]);
    let mut world = new_world();
    let legs: Vec<_> = start
        .capsules
        .iter()
        .map(|capsule| {
            let body = RigidBodyBuilder::kinematic_position_based().pose(pose_of(capsule, Vector::ZERO));
            let radius = Real::max(Real::from(capsule.start_radius), Real::from(capsule.end_radius));
            let half = Real::from((capsule.end - capsule.start).length()) * 0.5;
            world.insert(body, ColliderBuilder::capsule_y(half, radius).friction(0.0)).0
        })
        .collect();
    let triangles = cloth.triangles.iter().map(|t| t.map(|corner| corner as u32)).collect();
    let rest = cloth.vertices.iter().map(|v| to_rapier(v.position)).collect();
    let builder = SoftBodyBuilder::trimesh(rest, triangles)
        .expect("the cloth has triangles")
        .mass(MASS_KG)
        .linear_damping(AIR_DRAG_PER_SEC)
        .particle_radius(THICKNESS_M)
        .pinned_particles((0..cloth.vertices.len()).filter(|v| drape.is_sewn(*v)).map(|v| v as u32));
    let body = world.insert_soft_body(builder);
    let soft = world.soft_bodies.get_mut(body).unwrap();
    start.places.iter().enumerate().for_each(|(vertex, place)| soft.set_particle_position(vertex, to_rapier(*place)));

    let mut entity = Vector::ZERO;
    recording
        .ticks
        .iter()
        .enumerate()
        .map(|(tick, now)| {
            if tick > 0 {
                entity += to_rapier(now.moved);
            }
            let held = drape.held(now);
            for (leg, capsule) in legs.iter().zip(&held.capsules) {
                world.bodies[*leg].set_next_kinematic_position(pose_of(capsule, entity));
            }
            let soft = world.soft_bodies.get_mut(body).unwrap();
            for vertex in (0..held.places.len()).filter(|vertex| drape.is_sewn(*vertex)) {
                soft.set_particle_kinematic_target(vertex, to_rapier(held.places[vertex]) + entity);
            }
            world.step();
            world.soft_bodies[body]
                .particle_positions()
                .map(|at| {
                    let at = at - entity;
                    Vec3::new(at.x as f32, at.y as f32, at.z as f32)
                })
                .collect()
        })
        .collect()
}
