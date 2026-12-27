//! Floating. Rapier has none, so the lift and the drag of the water are forces that act for one step.

use plana_world::entity::EntityId;
use rapier3d_f64::prelude::{
    Collider, ColliderSet, Pose, Real, RigidBody, RigidBodyHandle, Vector,
};

use crate::bodies::Simulation;
use crate::convert::{point, vector};
use crate::physics_world::GRAVITY_MPS2;
use crate::requests::BodyBuoyancyRequest;
use crate::shapes::triangles_of;

const WATER_KG_PER_M3: Real = 1000.0;
/// The capsules of a ragdoll are thinner than the person, so their volume does not say how it floats. Lighter than a
/// person is, for the air in lungs and clothes.
const PERSON_KG_PER_M3: Real = 850.0;
/// Of the area that the body turns to the water, with the square of the speed.
const DRAG: Real = 0.5;
const TURN_DAMPING_PER_SEC: Real = 1.5;
/// That drag fades at a low speed. The waves a body makes also stop its slow bobbing.
const WAVE_DAMPING_PER_SEC: Real = 1.0;

#[derive(Clone, Copy, Debug)]
struct Part {
    volume_m3: Real,
    center: Vector,
}

/// The part of a closed surface under the water. Tetrahedra from one point of the water's level to every triangle: those
/// of the lid that the level cuts are flat, so the lid need not be built.
fn part_below(
    corners: &[Vector],
    triangles: &[[u32; 3]],
    apex: Vector,
    height: impl Fn(Vector) -> Real,
) -> Part {
    let (mut volume, mut moment) = (0.0, Vector::ZERO);
    let mut add = |a: Vector, b: Vector, c: Vector| {
        let part = (a - apex).dot((b - apex).cross(c - apex)) / 6.0;
        volume += part;
        moment += (apex + a + b + c) * (part * 0.25);
    };
    for triangle in triangles {
        let triangle = triangle.map(|corner| corners[corner as usize]);
        let mut kept = [Vector::ZERO; 4];
        let mut count = 0;
        for side in 0..3 {
            let (from, to) = (triangle[side], triangle[(side + 1) % 3]);
            let (from_m, to_m) = (height(from), height(to));
            if from_m <= 0.0 {
                kept[count] = from;
                count += 1;
            }
            if (from_m <= 0.0) != (to_m <= 0.0) {
                kept[count] = from + (to - from) * (from_m / (from_m - to_m));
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
    Part {
        volume_m3: volume.max(0.0),
        center: moment / volume.max(1e-12),
    }
}

/// How much of the body is under water, from 0 to 1, and the middle of that part.
struct Submersion {
    volume_m3: Real,
    fraction: Real,
    center: Vector,
}

fn submersion_of(collider: &Collider, surface: Vector, up: Vector) -> Option<Submersion> {
    let (corners, triangles) = triangles_of(collider.shape())?;
    let place = collider.position();
    let corners: Vec<Vector> = (corners.iter())
        .map(|corner| place.transform_point(*corner))
        .collect();
    let whole = part_below(&corners, &triangles, place.translation, |_| -1.0);
    let height = |corner: Vector| (corner - surface).dot(up);
    let apex = place.translation - up * height(place.translation);
    let under = part_below(&corners, &triangles, apex, height);
    let is_wet = whole.volume_m3 > 1e-9 && under.volume_m3 > 0.0;
    is_wet.then(|| Submersion {
        volume_m3: whole.volume_m3,
        fraction: (under.volume_m3 / whole.volume_m3).min(1.0),
        center: under.center,
    })
}

/// The area that a body turns to what flows along `direction`.
fn area_against(collider: &Collider, direction: Vector) -> Real {
    let size = collider.shape().compute_local_aabb().half_extents() * 2.0;
    let place: &Pose = collider.position();
    let direction = (place.rotation.inverse() * direction).abs();
    direction.dot(Vector::new(
        size.y * size.z,
        size.z * size.x,
        size.x * size.y,
    ))
}

fn float(
    body: &mut RigidBody,
    colliders: &ColliderSet,
    water: &BodyBuoyancyRequest,
    density: Option<Real>,
    delta_sec: Real,
) -> bool {
    // On level water a body at rest stays asleep, or everything that floats would be simulated for ever.
    if !body.is_dynamic() || (body.is_sleeping() && !water.water_has_waves) {
        return false;
    }
    let up = vector(water.water_normal).normalize_or(Vector::Y);
    let Some(collider) = body.colliders().first().map(|it| &colliders[*it]) else {
        return false;
    };
    let Some(under) = submersion_of(collider, point(water.water_surface), up) else {
        return false;
    };
    let mass = body.mass();
    let density = density.unwrap_or(mass / under.volume_m3);
    let water_per_body = WATER_KG_PER_M3 / density;
    if body.is_sleeping() {
        body.wake_up(true);
    }
    // On its way up a body can hang almost still for a moment, which Rapier takes for rest.
    if water.water_has_waves || (water_per_body > 1.0 && under.fraction > 0.99) {
        body.activation_mut().time_since_can_sleep = 0.0;
    }

    let displaced = water_per_body * under.fraction;
    // No drag may turn the movement round within the tick.
    let slowed = |per_sec: Real| per_sec.min(1.0 / delta_sec);
    let flow = vector(water.water_velocity_mps);
    let against = flow - body.velocity_at_point(under.center);
    let speed = against.length();
    let area = area_against(collider, against.normalize_or_zero());
    let drag_per_sec = 0.5 * WATER_KG_PER_M3 * DRAG * area * speed * under.fraction / mass;
    let lift = Vector::Y * (-Real::from(GRAVITY_MPS2) * body.gravity_scale() * displaced);
    body.add_force_at_point(
        (lift + against * slowed(drag_per_sec)) * mass,
        under.center,
        false,
    );
    let bobbing = (flow - body.linvel()) * slowed(WAVE_DAMPING_PER_SEC * displaced);
    body.add_force(bobbing * mass, false);
    let turning = body.angvel() * (1.0 - slowed(TURN_DAMPING_PER_SEC * under.fraction) * delta_sec);
    body.set_angvel(turning, false);
    true
}

impl Simulation {
    /// The bodies that the water holds in the coming step; their forces end with it.
    pub(crate) fn float(
        &mut self,
        entity: EntityId,
        water: &BodyBuoyancyRequest,
        delta_sec: f32,
    ) -> Vec<RigidBodyHandle> {
        let (bodies, density) = match (self.ragdolls.get(&entity), self.bodies.get(&entity)) {
            (Some(ragdoll), _) => (ragdoll.limbs.to_vec(), Some(PERSON_KG_PER_M3)),
            (None, Some(body)) => (vec![body.handle], None),
            (None, None) => return Vec::new(),
        };
        let rapier = &mut self.rapier;
        let delta_sec = Real::from(delta_sec);
        (bodies.into_iter())
            .filter(|handle| {
                let body = &mut rapier.bodies[*handle];
                float(body, &rapier.colliders, water, density, delta_sec)
            })
            .collect()
    }

    pub(crate) fn end_floating(&mut self, floated: &[RigidBodyHandle]) {
        for body in floated {
            let body = &mut self.rapier.bodies[*body];
            body.reset_forces(false);
            body.reset_torques(false);
        }
    }
}
