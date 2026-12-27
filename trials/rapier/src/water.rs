//! Floating. Rapier has none, so this adds the lift and the drag of the water before every step.

use crate::rapier::prelude::*;

const WATER_KG_PER_M3: Real = 1000.0;
const LINEAR_DRAG: Real = 0.5;
const ANGULAR_DRAG: Real = 0.5;
/// Up and down, against bobbing for ever.
const WAVE_DAMPING_PER_SEC: Real = 1.0;

#[derive(Clone, Copy, Debug)]
pub struct Submerged {
    pub volume: Real,
    pub center: Vector,
}

/// A closed surface whose part under water can be measured.
#[derive(Clone, Debug)]
pub struct Hull {
    vertices: Vec<Vector>,
    triangles: Vec<[u32; 3]>,
    pub volume: Real,
}

impl Hull {
    pub fn new((vertices, triangles): (Vec<Vector>, Vec<[u32; 3]>)) -> Self {
        let mut hull = Self { vertices, triangles, volume: 0.0 };
        hull.volume = hull.below(&Pose::IDENTITY, Real::INFINITY).volume;
        hull
    }

    /// The part below the level. Tetrahedra from one point of the level to every triangle: those of the lid that the
    /// level cuts are flat, so the lid need not be built.
    pub fn below(&self, pose: &Pose, level: Real) -> Submerged {
        let placed: Vec<Vector> = self.vertices.iter().map(|v| pose.transform_point(*v)).collect();
        let top = placed.iter().fold(Real::NEG_INFINITY, |top, v| top.max(v.y));
        let level = level.min(top);
        let apex = Vector::new(pose.translation.x, level, pose.translation.z);
        let (mut volume, mut moment) = (0.0, Vector::ZERO);
        let mut add = |a: Vector, b: Vector, c: Vector| {
            let part = (a - apex).dot((b - apex).cross(c - apex)) / 6.0;
            volume += part;
            moment += (apex + a + b + c) * (part * 0.25);
        };
        for triangle in &self.triangles {
            let corners = triangle.map(|corner| placed[corner as usize]);
            let mut kept = [Vector::ZERO; 4];
            let mut count = 0;
            for corner in 0..3 {
                let (from, to) = (corners[corner], corners[(corner + 1) % 3]);
                let (from_below, to_below) = (from.y <= level, to.y <= level);
                if from_below {
                    kept[count] = from;
                    count += 1;
                }
                if from_below != to_below {
                    kept[count] = from + (to - from) * ((level - from.y) / (to.y - from.y));
                    count += 1;
                }
            }
            if count >= 3 {
                add(kept[0], kept[1], kept[2]);
            }
            if count == 4 {
                add(kept[0], kept[2], kept[3]);
            }
        }
        let center = if volume > 1e-9 { moment / volume } else { pose.translation };
        Submerged { volume: volume.max(0.0), center }
    }
}

/// `density` replaces the body's own, as for the limbs of a ragdoll, whose capsules are bigger than a body.
///
/// A force and not an impulse: Rapier spreads gravity over the small steps of a tick, and an impulse at its start leaves
/// a body at rest with the speed of the last small steps.
pub fn float(body: &mut RigidBody, hull: &Hull, level: Real, density: Option<Real>, gravity: Real, sec: Real) {
    body.reset_forces(false);
    body.reset_torques(false);
    if body.is_sleeping() {
        return;
    }
    let under = hull.below(body.position(), level);
    if under.volume <= 0.0 {
        return;
    }
    let mass = body.mass();
    let density = density.unwrap_or(mass / hull.volume);
    let water_per_body = WATER_KG_PER_M3 / density * under.volume / hull.volume;
    let velocity = body.velocity_at_point(under.center);
    // No drag may turn the movement round within the tick.
    let slowed = |per_sec: Real| (per_sec * water_per_body).min(1.0 / sec);
    let bobbing = Vector::Y * (velocity.y * slowed(WAVE_DAMPING_PER_SEC));
    let drag = velocity * slowed(LINEAR_DRAG);
    let lift = Vector::Y * (gravity * water_per_body);
    body.add_force_at_point((lift + bobbing + drag) * -mass, under.center, false);
    let turning = body.angvel() * (1.0 - slowed(ANGULAR_DRAG) * sec);
    body.set_angvel(turning, false);
}
