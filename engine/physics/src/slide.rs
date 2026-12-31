//! Moves a capsule along what is in its way.
//!
//! Rapier's own character controller turns from one surface into the other where two meet, a wall and uneven ground or
//! the corner of two rocks, and there it sticks or trembles. This one goes along all of them at once.

use rapier3d_f64::control::{CharacterLength, KinematicCharacterController};
use rapier3d_f64::parry::query::{ShapeCastHit, ShapeCastOptions};
use rapier3d_f64::prelude::{
    Capsule, Collider, ColliderHandle, Pose, QueryFilterFlags, QueryPipeline, Ray, Real, RigidBody,
    Vector,
};

/// Between the capsule and what it touches; the feet are drawn on the ground all the same.
pub(crate) const GAP_M: Real = 0.02;
/// How much ground a step must have for the capsule to climb it.
const MIN_STEP_WIDTH_M: Real = 0.15;
/// A shorter displacement is none.
const STANDS_STILL_M: Real = 1e-5;
/// Off everything it touches, so that the next cast does not start in it.
const NUDGE_M: Real = 1e-4;

/// What the capsule hit on its way.
pub(crate) struct Hit {
    pub collider: ColliderHandle,
    pub point: Vector,
    /// Out of what it hit.
    pub normal: Vector,
    pub remaining: Vector,
}

/// How a character on its feet follows the ground.
#[derive(Clone, Copy)]
pub(crate) struct Footing {
    pub step_up_m: Real,
    pub step_down_m: Real,
}

#[derive(Clone, Copy)]
pub(crate) struct Slider<'a> {
    pub bodies: QueryPipeline<'a>,
    pub capsule: Capsule,
    /// The height of the normal of the steepest slope it climbs.
    pub steepest: Real,
}

impl Slider<'_> {
    fn without_loose_bodies(&self) -> Self {
        let mut fixed = *self;
        fixed.bodies.filter.flags |= QueryFilterFlags::EXCLUDE_DYNAMIC;
        fixed
    }

    /// How far the capsule gets from there.
    pub fn slide(
        &self,
        start: Vector,
        displacement: Vector,
        footing: Option<Footing>,
        mut note: impl FnMut(&Hit),
    ) -> Vector {
        const MAX_HITS: usize = 8;
        let is_still = displacement.length() <= STANDS_STILL_M;
        // A loose body in the way out would hold it in the wall for good; `meet_bodies` moves that one aside.
        let (way, displacement, climbs) = if is_still {
            let fixed = self.without_loose_bodies();
            let displacement = fixed.leave_overlaps(start);
            (fixed, displacement, None)
        } else {
            (*self, displacement, footing)
        };
        let max_hits = if displacement.length() <= STANDS_STILL_M {
            0
        } else {
            MAX_HITS
        };
        let mut place = start;
        let mut wanted = displacement;
        let mut rest = displacement;
        // All of them together, or it would turn from the one into the other where two meet.
        let mut touched = Vec::new();
        for _ in 0..max_hits {
            let Some((collider, hit)) = way.cast(place, rest) else {
                place += rest;
                break;
            };
            let left = 1.0 - (hit.time_of_impact / rest.length()).min(1.0);
            place += rest * (1.0 - left);
            rest *= left;
            wanted *= left;
            note(&Hit {
                collider,
                point: hit.witness1,
                normal: hit.normal1,
                remaining: rest,
            });
            let is_steep = hit.normal1.y < self.steepest;
            if let Some(footing) = climbs.filter(|_| is_steep)
                && let Some(step) = self.step_up(place, wanted, footing.step_up_m)
            {
                place += step;
                let ahead = Vector::new(step.x, 0.0, step.z);
                if ahead.length() >= wanted.length() {
                    break;
                }
                wanted -= ahead;
                rest = wanted;
                touched.clear();
                continue;
            }
            let level = Vector::new(wanted.x, 0.0, wanted.z);
            if climbs.is_some()
                && !is_steep
                && touched.is_empty()
                && level.dot(hit.normal1) < 0.0
                && self.is_step_edge(collider, &hit)
            {
                // The round foot rolls up over the edge of a step without losing way: only a slope costs some.
                rest = level + Vector::Y * (NUDGE_M - level.dot(hit.normal1) / hit.normal1.y);
                touched.push(hit.normal1);
                continue;
            }
            touched.push(hit.normal1);
            if is_steep {
                // Along a wall, not up.
                let normal = Vector::new(hit.normal1.x, 0.0, hit.normal1.z);
                touched.push(normal.normalize_or_zero());
            }
            // Apart, or running against a steep slope would hold the character up on it.
            let fall = Vector::Y * wanted.y;
            rest = push_out_of(wanted - fall, &touched, NUDGE_M) + push_out_of(fall, &touched, 0.0);
        }
        if let Some(footing) = footing
            && place.y <= start.y
            && let Some((_, hit)) = self.cast(place, -Vector::Y * footing.step_down_m)
        {
            place.y -= hit.time_of_impact;
        }
        place - start
    }

    /// Up onto a step, if there is room for it over the edge.
    fn step_up(&self, place: Vector, rest: Vector, height_m: Real) -> Option<Vector> {
        let ahead = Vector::new(rest.x, 0.0, rest.z);
        let over_edge = ahead.try_normalize()? * MIN_STEP_WIDTH_M;
        let up = Vector::Y * height_m;
        if self.cast(place, up).is_some() || self.cast(place + up, over_edge).is_some() {
            return None;
        }
        let ahead = ahead.clamp_length_max(MIN_STEP_WIDTH_M);
        let land = |over: Vector| {
            let (collider, ground) = self.cast(place + up + over, -up)?;
            let step = Vector::Y * (height_m - ground.time_of_impact);
            Some((&self.bodies.colliders[collider], ground, step))
        };
        let is_flat = |ground: &Collider, hit: &ShapeCastHit| {
            is_edge_flat(ground, hit.witness1, hit.normal1, self.steepest)
        };
        let (ground, hit, step) = land(over_edge)?;
        let is_on_top = hit.normal1.y >= self.steepest;
        if step.y <= 0.0 || !(is_on_top || is_flat(ground, &hit)) {
            return None;
        }
        // The round foot rolls up over the edge, unless it would slide back down in front of it or push it away.
        let body = ground
            .parent()
            .and_then(|body| self.bodies.bodies.get(body));
        let is_loose = body.is_some_and(RigidBody::is_dynamic);
        let rolls = land(ahead).filter(|(ground, hit, _)| !is_loose && is_flat(ground, hit));
        Some(match rolls {
            Some((_, _, step)) => step + ahead,
            None if is_on_top => step + ahead,
            None => step + over_edge,
        })
    }

    fn is_step_edge(&self, collider: ColliderHandle, hit: &ShapeCastHit) -> bool {
        const FLATTER_ON_TOP: Real = 0.01;
        flatness_over_edge(&self.bodies.colliders[collider], hit.witness1, hit.normal1)
            .is_some_and(|flatness| flatness > hit.normal1.y + FLATTER_ON_TOP)
    }

    /// Rapier finds how deep two shapes overlap slowly and roughly when one is round, and asks for it at every triangle
    /// under the feet. The line in the middle of the capsule, kept a radius away, moves the same and never overlaps.
    ///
    /// Where a cast begins right at that distance, Parry at rare places finds the hit centimeters too late. So it
    /// begins a little before.
    fn cast(&self, place: Vector, displacement: Vector) -> Option<(ColliderHandle, ShapeCastHit)> {
        let options = ShapeCastOptions {
            target_distance: self.capsule.radius + GAP_M,
            stop_at_penetration: false,
            max_time_of_impact: displacement.length() + NUDGE_M,
            compute_impact_geometry_on_penetration: true,
        };
        let direction = displacement.normalize_or_zero();
        let before = Pose::from_translation(place - direction * NUDGE_M);
        let (collider, mut hit) =
            (self.bodies).cast_shape(&before, direction, &self.capsule.segment, options)?;
        hit.time_of_impact = (hit.time_of_impact - NUDGE_M).max(0.0);
        Some((collider, hit))
    }

    /// The way out of what moved into it while it stood.
    /// Rapier's controller finds it when it has no way to go.
    fn leave_overlaps(&self, place: Vector) -> Vector {
        let controller = KinematicCharacterController {
            offset: CharacterLength::Absolute(GAP_M),
            snap_to_ground: None,
            ..KinematicCharacterController::default()
        };
        let place = Pose::from_translation(place);
        let moved = controller.move_shape(
            1.0,
            &self.bodies,
            &self.capsule,
            &place,
            Vector::ZERO,
            |_| (),
        );
        moved.translation
    }
}

/// Of the ground below the round foot when it is rolled over an edge.
pub(crate) fn is_edge_flat(
    ground: &Collider,
    contact: Vector,
    normal: Vector,
    steepest: Real,
) -> bool {
    flatness_over_edge(ground, contact, normal).is_some_and(|flatness| flatness >= steepest)
}

/// As the height of its normal.
fn flatness_over_edge(ground: &Collider, contact: Vector, normal: Vector) -> Option<Real> {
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
        .map(|hit| hit.normal.y)
}

/// The displacement closest to the wanted one that goes into none of the surfaces with these normals, but so far off each.
fn push_out_of(wanted: Vector, normals: &[Vector], off_m: Real) -> Vector {
    const ROUNDS: usize = 32;
    let mut pushes = vec![0.0; normals.len()];
    let mut displacement = wanted;
    for _ in 0..ROUNDS {
        for (push, normal) in pushes.iter_mut().zip(normals) {
            let needed = Real::max(*push + off_m - displacement.dot(*normal), 0.0);
            displacement += *normal * (needed - *push);
            *push = needed;
        }
    }
    displacement
}

/// How flat the ground is that several slopes make together, as the height of its normal: 1 in a pit, and in a ditch
/// as flat as the ditch runs.
pub(crate) fn flatness_of(normals: &[Vector]) -> Real {
    let fall = push_out_of(-Vector::Y, normals, 0.0);
    (Vector::Y + fall).normalize_or_zero().y
}
