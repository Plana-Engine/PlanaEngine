//! Floating. Rapier has none, so the lift and the drag of the water are forces that act for one step.

use plana_world::entity::EntityId;
use rapier3d_f64::parry::bounding_volume::BoundingVolume;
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

fn submersion_of(colliders: &[&Collider], surface: Vector, up: Vector) -> Option<Submersion> {
    let (mut volume_m3, mut under_m3, mut moment) = (0.0, 0.0, Vector::ZERO);
    for collider in colliders {
        let (corners, triangles) = triangles_of(collider.shape())?;
        let place = collider.position();
        let corners: Vec<Vector> = (corners.iter())
            .map(|corner| place.transform_point(*corner))
            .collect();
        volume_m3 += part_below(&corners, &triangles, place.translation, |_| -1.0).volume_m3;
        let height = |corner: Vector| (corner - surface).dot(up);
        let apex = place.translation - up * height(place.translation);
        let under = part_below(&corners, &triangles, apex, height);
        under_m3 += under.volume_m3;
        moment += under.center * under.volume_m3;
    }
    let is_wet = volume_m3 > 1e-9 && under_m3 > 0.0;
    is_wet.then(|| Submersion {
        volume_m3,
        fraction: (under_m3 / volume_m3).min(1.0),
        center: moment / under_m3,
    })
}

/// The area that a body turns to what flows along `direction`.
fn area_against(colliders: &[&Collider], direction: Vector) -> Real {
    let place: &Pose = colliders[0].position();
    let bounds = (colliders.iter())
        .map(|part| part.shape().compute_aabb(&place.inv_mul(part.position())))
        .reduce(|all, part| all.merged(&part));
    let size = bounds.map_or(Vector::ZERO, |bounds| bounds.extents());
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
    if !body.is_dynamic() {
        return false;
    }
    let up = vector(water.water_normal).normalize_or(Vector::Y);
    let colliders: Vec<_> = body.colliders().iter().map(|it| &colliders[*it]).collect();
    let flow = vector(water.water_velocity_mps);
    // As deep as it is in the middle of the tick, or the late lift would throw a light body higher each time.
    let rise = up * ((body.linvel() - flow).dot(up) * delta_sec * 0.5);
    let Some(under) = submersion_of(&colliders, point(water.water_surface) - rise, up) else {
        return false;
    };
    // That of the body itself lacks this step's water only after the next one.
    let mass: Real = colliders.iter().map(|collider| collider.mass()).sum();
    let density = density.unwrap_or(mass / under.volume_m3);
    let water_per_body = WATER_KG_PER_M3 / density;
    // On its way up a body can hang almost still for a moment, which Rapier takes for rest.
    if water.water_has_waves || (water_per_body > 1.0 && under.fraction > 0.99) {
        body.activation_mut().time_since_can_sleep = 0.0;
    }

    let displaced = water_per_body * under.fraction;
    // A body has to move water to move, which matters for one far lighter than water: it would shoot into the air. With
    // that mass it rises with 3 g at most.
    let water_mass = mass * (displaced - 4.0).max(0.0);
    body.set_additional_mass(water_mass, false);
    let moved_mass = mass + water_mass;
    let against = flow - body.velocity_at_point(under.center);
    let speed = against.length();
    let area = area_against(&colliders, against.normalize_or_zero());
    let drag = 0.5 * WATER_KG_PER_M3 * DRAG * area * speed * under.fraction;
    let bobbing = WAVE_DAMPING_PER_SEC * displaced * mass;
    // Together they may not turn the movement round within the tick.
    let strongest = moved_mass / delta_sec;
    let kept = (strongest / (drag + bobbing)).min(1.0);
    let weight_per_kg = Vector::Y * (-Real::from(GRAVITY_MPS2) * body.gravity_scale());
    let lift = weight_per_kg * (mass * displaced);
    body.add_force_at_point(lift + against * (drag * kept), under.center, false);
    // Gravity pulls at the added mass too, but water in water weighs nothing.
    let bobbing = (flow - body.linvel()) * (bobbing * kept);
    body.add_force(weight_per_kg * water_mass + bobbing, false);
    let turned = (TURN_DAMPING_PER_SEC * under.fraction * delta_sec).min(1.0);
    let turning = body.angvel() * (1.0 - turned);
    body.set_angvel(turning, false);
    true
}

/// The water around a body, as far as a change of it can wake the body.
#[derive(Clone, Copy, Debug)]
pub(crate) struct WaterOfBody {
    /// How far the surface is above the body.
    height_m: Real,
    velocity_mps: Vector,
}

impl WaterOfBody {
    fn of(body: &RigidBody, water: &BodyBuoyancyRequest) -> Self {
        let up = vector(water.water_normal).normalize_or(Vector::Y);
        Self {
            height_m: (point(water.water_surface) - body.translation()).dot(up),
            velocity_mps: vector(water.water_velocity_mps),
        }
    }

    fn is_like(&self, other: &Self) -> bool {
        const SAME_HEIGHT_M: Real = 0.005;
        const SAME_VELOCITY_MPS: Real = 0.01;
        (self.height_m - other.height_m).abs() < SAME_HEIGHT_M
            && (self.velocity_mps - other.velocity_mps).length() < SAME_VELOCITY_MPS
    }
}

impl Simulation {
    /// Lets the bodies float in the coming step and returns them; their forces end with it.
    pub(crate) fn float(
        &mut self,
        waters: &[(EntityId, BodyBuoyancyRequest)],
        delta_sec: f32,
    ) -> Vec<RigidBodyHandle> {
        let mut left = std::mem::take(&mut self.water_of);
        let mut floated = Vec::new();
        for (entity, water) in waters {
            let (bodies, density) = match (self.ragdolls.get(entity), self.bodies.get(entity)) {
                (Some(ragdoll), _) => (ragdoll.limbs.to_vec(), Some(PERSON_KG_PER_M3)),
                (None, Some(body)) => (body.handle.into_iter().collect(), None),
                (None, None) => continue,
            };
            for handle in bodies {
                let body = &mut self.rapier.bodies[handle];
                let now = WaterOfBody::of(body, water);
                let before = left.remove(&handle.into_raw_parts());
                // On level water a body at rest stays asleep, or everything that floats would be simulated for ever.
                if let Some(before) = before.filter(|before| {
                    body.is_sleeping() && !water.water_has_waves && before.is_like(&now)
                }) {
                    self.water_of.insert(handle.into_raw_parts(), before);
                    continue;
                }
                if body.is_sleeping() {
                    body.wake_up(true);
                }
                if float(
                    body,
                    &self.rapier.colliders,
                    water,
                    density,
                    delta_sec.into(),
                ) {
                    floated.push(handle);
                }
                self.water_of.insert(handle.into_raw_parts(), now);
            }
        }
        for (index, generation) in left.into_keys() {
            let dry = RigidBodyHandle::from_raw_parts(index, generation);
            if self.rapier.bodies.contains(dry) {
                self.rapier.wake_up(dry, true);
            }
        }
        floated
    }

    pub(crate) fn end_floating(&mut self, floated: &[RigidBodyHandle]) {
        for body in floated {
            let body = &mut self.rapier.bodies[*body];
            body.reset_forces(false);
            body.reset_torques(false);
            body.set_additional_mass(0.0, false);
        }
    }
}
