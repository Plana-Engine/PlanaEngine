//! A small solver of our own: position based, in short substeps, only what a coat needs.

use super::Vec3;
use super::drape::{Drape, GRAVITY, Held, MASS_KG, PlacedCapsule};
use super::recording::{Recording, TICK_SEC};

#[derive(Clone, Copy, Debug)]
pub struct OwnSettings {
    pub substeps: usize,
    pub iterations: usize,
    pub stretch_compliance: f32,
    pub bend_compliance: f32,
}

#[derive(Clone, Debug, Default, PartialEq)]
pub struct ClothState {
    pub positions: Vec<Vec3>,
    pub velocities: Vec<Vec3>,
}

/// Where the cloth is at every tick of the recording.
pub fn simulate(recording: &Recording, settings: OwnSettings) -> Vec<Vec<Vec3>> {
    let drape = Drape::new(&recording.cloth);
    let solver = OwnSolver::new(&drape, settings);
    let mut state = ClothState::default();
    (0..recording.ticks.len())
        .map(|tick| {
            solver.step(recording, tick, &mut state);
            state.positions.clone()
        })
        .collect()
}

pub struct OwnSolver<'a> {
    drape: &'a Drape<'a>,
    settings: OwnSettings,
    rest_angles: Vec<f32>,
    inverse_masses: Vec<f32>,
}

impl<'a> OwnSolver<'a> {
    pub fn new(drape: &'a Drape<'a>, settings: OwnSettings) -> Self {
        let vertices = &drape.cloth.vertices;
        let inverse_mass = vertices.len() as f32 / MASS_KG;
        let rest =
            |hinge: &[usize; 4]| Bend::of(hinge.map(|vertex| vertices[vertex].position)).map_or(0.0, |b| b.angle);
        Self {
            drape,
            settings,
            rest_angles: drape.hinges.iter().map(rest).collect(),
            inverse_masses: (0..vertices.len()).map(|v| if drape.is_sewn(v) { 0.0 } else { inverse_mass }).collect(),
        }
    }

    pub fn step(&self, recording: &Recording, tick: usize, state: &mut ClothState) {
        let now = &recording.ticks[tick];
        let held = self.drape.held(now, Vec3::ZERO);
        if state.positions.is_empty() {
            state.positions.clone_from(&held.places);
            state.velocities = vec![Vec3::ZERO; held.places.len()];
        }
        let before = if tick == 0 { held.clone() } else { self.drape.held(&recording.ticks[tick - 1], -now.moved) };
        if tick > 0 {
            state.positions.iter_mut().for_each(|position| *position -= now.moved);
        }
        self.drape.blow(&mut state.velocities, &held.normals, now.wind, TICK_SEC);

        let sec = TICK_SEC / self.settings.substeps as f32;
        for substep in 0..self.settings.substeps {
            let share = (substep + 1) as f32 / self.settings.substeps as f32;
            self.substep(state, &between(&before, &held, share), sec);
        }
        self.drape.keep_over_underlay(&mut state.positions, &mut state.velocities, now);
    }

    fn substep(&self, state: &mut ClothState, held: &Held, sec: f32) {
        let start = state.positions.clone();
        for (vertex, (position, velocity)) in state.positions.iter_mut().zip(&mut state.velocities).enumerate() {
            if self.inverse_masses[vertex] > 0.0 {
                *velocity += GRAVITY * sec;
                *position += *velocity * sec;
            } else {
                *position = held.places[vertex];
            }
        }
        for _ in 0..self.settings.iterations {
            self.bend(&mut state.positions, sec);
            self.stretch(&mut state.positions, sec);
        }
        self.drape.tether(&mut state.positions);
        self.drape.hold(&mut state.positions, held);
        self.drape.keep_out_of_capsules(&mut state.positions, &held.capsules);
        for ((velocity, position), start) in state.velocities.iter_mut().zip(&state.positions).zip(start) {
            *velocity = (*position - start) / sec;
        }
    }

    fn stretch(&self, positions: &mut [Vec3], sec: f32) {
        let give = self.settings.stretch_compliance / (sec * sec);
        for edge in &self.drape.edges {
            let [a, b] = edge.ends;
            let (mass_a, mass_b) = (self.inverse_masses[a], self.inverse_masses[b]);
            let apart = positions[b] - positions[a];
            let length = apart.length();
            if mass_a + mass_b > 0.0 && length > 1e-9 {
                let push = apart * ((length - edge.length) / (length * (mass_a + mass_b + give)));
                positions[a] += push * mass_a;
                positions[b] -= push * mass_b;
            }
        }
    }

    fn bend(&self, positions: &mut [Vec3], sec: f32) {
        let give = self.settings.bend_compliance / (sec * sec);
        for (hinge, rest) in self.drape.hinges.iter().zip(&self.rest_angles) {
            let Some(bend) = Bend::of(hinge.map(|vertex| positions[vertex])) else { continue };
            let mut weight = give;
            for (vertex, gradient) in hinge.iter().zip(&bend.gradients) {
                weight += self.inverse_masses[*vertex] * gradient.length_squared();
            }
            let full_turn = std::f32::consts::TAU;
            let off = bend.angle - rest;
            let off = off - full_turn * (off / full_turn).round();
            for (vertex, gradient) in hinge.iter().zip(&bend.gradients) {
                positions[*vertex] -= *gradient * (off * self.inverse_masses[*vertex] / weight);
            }
        }
    }
}

fn between(before: &Held, now: &Held, share: f32) -> Held {
    let mix = |from: &[Vec3], to: &[Vec3]| from.iter().zip(to).map(|(a, b)| a.lerp(*b, share)).collect();
    Held {
        places: mix(&before.places, &now.places),
        normals: mix(&before.normals, &now.normals),
        capsules: before
            .capsules
            .iter()
            .zip(&now.capsules)
            .map(|(before, now)| PlacedCapsule::between(before, now, share))
            .collect(),
    }
}

/// The angle between two triangles on both sides of an edge, and how each corner changes it.
struct Bend {
    angle: f32,
    gradients: [Vec3; 4],
}

impl Bend {
    fn of([a, b, left, right]: [Vec3; 4]) -> Option<Self> {
        let edge = b - a;
        let length = edge.length();
        let (normal_left, normal_right) = ((left - a).cross(left - b), (right - b).cross(right - a));
        let (square_left, square_right) = (normal_left.length_squared(), normal_right.length_squared());
        if length < 1e-6 || square_left < 1e-16 || square_right < 1e-16 {
            return None;
        }
        let (by_left, by_right) = (normal_left / square_left, normal_right / square_right);
        let sin = normal_left.cross(normal_right).dot(edge) / length;
        let angle = -sin.atan2(normal_left.dot(normal_right));
        let along = |point: Vec3, end: Vec3| (point - end).dot(edge) / length;
        let gradients = [
            by_left * along(left, b) + by_right * along(right, b),
            by_left * -along(left, a) + by_right * -along(right, a),
            by_left * length,
            by_right * length,
        ];
        Some(Self { angle, gradients })
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn bend_gradients_match_small_moves() {
        let points =
            [Vec3::new(0.0, 0.0, 0.0), Vec3::new(0.1, 0.9, 0.05), Vec3::new(-0.8, 0.4, 0.3), Vec3::new(0.7, 0.5, -0.2)];
        let bend = Bend::of(points).unwrap();
        for corner in 0..4 {
            for axis in 0..3 {
                let moved = |by: f32| {
                    let mut points = points;
                    points[corner][axis] += by;
                    Bend::of(points).unwrap().angle
                };
                let measured = (moved(1e-2) - moved(-1e-2)) / 2e-2;
                let given = bend.gradients[corner][axis];
                assert!((measured - given).abs() < 0.01, "corner {corner} axis {axis}: {measured} against {given}");
            }
        }
    }
}
