//! The same cloth on Rapier's soft bodies. Rapier has edges, bending and contacts; what holds the cloth to the bones
//! has no counterpart there and runs as a pass of our own after every step.

use super::Vec3;
use super::drape::{Drape, MASS_KG, THICKNESS_M};
use super::recording::{Recording, TICK_SEC};
use crate::ragdoll::{WorldSettings, new_world};
use crate::rapier::prelude::*;

#[derive(Clone, Copy, Debug)]
pub struct SoftBodySettings {
    pub additional_iterations: usize,
    pub inner_iterations: usize,
    pub edge_hz: Real,
    pub bend_hz: Real,
}

fn to_rapier(v: Vec3) -> Vector {
    Vector::new(Real::from(v.x), Real::from(v.y), Real::from(v.z))
}

fn from_rapier(v: Vector) -> Vec3 {
    #[allow(clippy::unnecessary_cast, reason = "Real is f64 or f32")]
    Vec3::new(v.x as f32, v.y as f32, v.z as f32)
}

pub fn simulate(recording: &Recording, settings: SoftBodySettings) -> Vec<Vec<Vec3>> {
    let cloth = &recording.cloth;
    let drape = Drape::new(cloth);
    let start = drape.held(&recording.ticks[0], Vec3::ZERO);

    let mut world = new_world(WorldSettings::default());
    let material = SoftBodyMaterial {
        edge_softness: SpringCoefficients::new(settings.edge_hz, 1.0),
        bend_softness: SpringCoefficients::new(settings.bend_hz, 1.0),
        ..SoftBodyMaterial::default()
    };
    let builder = SoftBodyBuilder::new(cloth.vertices.iter().map(|v| to_rapier(v.position)).collect())
        .mass(Real::from(MASS_KG))
        .pinned_particles((0..cloth.vertices.len()).filter(|v| drape.is_sewn(*v)).map(|v| v as u32))
        .edges(drape.edges.iter().map(|edge| edge.ends.map(|end| end as u32)).collect())
        .dihedrals(drape.hinges.iter().map(|hinge| hinge.map(|vertex| vertex as u32)).collect())
        .material(material)
        .particle_radius(Real::from(THICKNESS_M))
        .no_surface_collider()
        .additional_solver_iterations(settings.additional_iterations)
        .additional_pgs_iterations(settings.inner_iterations)
        .can_sleep(false);
    let body = world.insert_soft_body(builder);
    if let Some(soft) = world.soft_bodies.get_mut(body) {
        for (vertex, place) in start.places.iter().enumerate() {
            soft.set_particle_position(vertex, to_rapier(*place));
        }
    }

    let mut positions = start.places;
    let mut velocities = vec![Vec3::ZERO; positions.len()];
    recording
        .ticks
        .iter()
        .enumerate()
        .map(|(tick, now)| {
            let held = drape.held(now, Vec3::ZERO);
            if tick > 0 {
                positions.iter_mut().for_each(|position| *position -= now.moved);
            }
            drape.blow(&mut velocities, &held.normals, now.wind, TICK_SEC);
            let before = positions.clone();
            if let Some(soft) = world.soft_bodies.get_mut(body) {
                for vertex in 0..positions.len() {
                    soft.set_particle_position(vertex, to_rapier(positions[vertex]));
                    if drape.is_sewn(vertex) {
                        soft.set_particle_kinematic_target(vertex, to_rapier(held.places[vertex]));
                    } else {
                        soft.set_particle_velocity(vertex, to_rapier(velocities[vertex]));
                    }
                }
            }
            world.step();
            let soft = &world.soft_bodies[body];
            positions = soft.particle_positions().map(from_rapier).collect();
            let solved = positions.clone();
            velocities = soft.particle_velocities().map(from_rapier).collect();
            drape.tether(&mut positions);
            drape.hold(&mut positions, &held);
            drape.keep_out_of_capsules(&mut positions, &held.capsules);
            for vertex in 0..positions.len() {
                if positions[vertex] != solved[vertex] {
                    velocities[vertex] = (positions[vertex] - before[vertex]) / TICK_SEC;
                }
            }
            drape.keep_over_underlay(&mut positions, &mut velocities, now);
            positions.clone()
        })
        .collect()
}
