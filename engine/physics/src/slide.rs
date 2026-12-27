//! Moves a capsule along what is in its way.
//!
//! Rapier's own character controller turns from one surface into the other where two meet, a wall and uneven ground or
//! the corner of two rocks, and there it sticks or trembles. This one goes along all of them at once.

use rapier3d_f64::control::{CharacterLength, KinematicCharacterController};
use rapier3d_f64::parry::query::{ShapeCastHit, ShapeCastOptions};
use rapier3d_f64::prelude::{Capsule, ColliderHandle, Pose, QueryPipeline, Real, Vector};

/// Between the capsule and what it touches; the feet are drawn on the ground all the same.
pub(crate) const GAP_M: Real = 0.02;
/// How much ground a step must have for the capsule to climb it.
const MIN_STEP_WIDTH_M: Real = 0.15;
/// A shorter way is none.
const STANDS_STILL_M: Real = 1e-5;
/// Off what it hit, so that the next cast does not start in it.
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

pub(crate) struct Slider<'a> {
    pub bodies: QueryPipeline<'a>,
    pub capsule: Capsule,
    /// The height of the normal of the steepest slope it climbs.
    pub steepest: Real,
}

impl Slider<'_> {
    /// How far the capsule gets from there on the way it wants to go.
    pub fn slide(
        &self,
        start: Vector,
        way: Vector,
        footing: Option<Footing>,
        mut note: impl FnMut(&Hit),
    ) -> Vector {
        const MAX_HITS: usize = 8;
        let is_still = way.length() <= STANDS_STILL_M;
        let mut place = if is_still {
            start + self.leave_overlaps(start)
        } else {
            start
        };
        let mut wanted = way;
        let mut rest = way;
        // All of them together, or it would turn from the one into the other where two meet.
        let mut touched = Vec::new();
        for _ in 0..if is_still { 0 } else { MAX_HITS } {
            let Some((collider, hit)) = self.cast(place, rest) else {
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
            if let Some(footing) = footing.filter(|_| is_steep)
                && let Some(step) = self.step_up(place, wanted, footing.step_up_m)
            {
                place += step;
                wanted -= Vector::new(step.x, 0.0, step.z);
                rest = wanted;
                touched.clear();
                continue;
            }
            touched.push(hit.normal1);
            let mut nudge = hit.normal1;
            if is_steep {
                // Along a wall, not up.
                nudge = Vector::new(nudge.x, 0.0, nudge.z).normalize_or_zero();
                touched.push(nudge);
            }
            // Apart, or running against a steep slope would hold the character up on it.
            let fall = Vector::Y * wanted.y;
            rest = way_between(wanted - fall, &touched)
                + way_between(fall, &touched)
                + nudge * NUDGE_M;
        }
        if let Some(footing) = footing
            && place.y <= start.y
            && let Some((_, hit)) = self.cast(place, -Vector::Y * footing.step_down_m)
        {
            place.y -= hit.time_of_impact;
        }
        place - start
    }

    /// Up onto a step and a little over its edge, if there is room.
    fn step_up(&self, place: Vector, rest: Vector, height_m: Real) -> Option<Vector> {
        let ahead = Vector::new(rest.x, 0.0, rest.z);
        let over_edge = ahead.try_normalize()? * MIN_STEP_WIDTH_M;
        let up = Vector::Y * height_m;
        if self.cast(place, up).is_some() || self.cast(place + up, over_edge).is_some() {
            return None;
        }
        let (_, ground) = self.cast(place + up + over_edge, -up)?;
        let step_m = height_m - ground.time_of_impact;
        let is_step = ground.normal1.y >= self.steepest && step_m > 0.0;
        is_step.then(|| Vector::Y * step_m + ahead.clamp_length_max(MIN_STEP_WIDTH_M))
    }

    /// Rapier finds how deep two shapes overlap slowly and roughly when one is round, and asks for it at every triangle
    /// under the feet. The line in the middle of the capsule, kept a radius away, moves the same and never overlaps.
    fn cast(&self, place: Vector, way: Vector) -> Option<(ColliderHandle, ShapeCastHit)> {
        let options = ShapeCastOptions {
            target_distance: self.capsule.radius + GAP_M,
            stop_at_penetration: false,
            max_time_of_impact: way.length(),
            compute_impact_geometry_on_penetration: true,
        };
        let place = Pose::from_translation(place);
        let direction = way.normalize_or_zero();
        (self.bodies).cast_shape(&place, direction, &self.capsule.segment, options)
    }

    /// Out of what moved into it while it stood. Rapier's controller does that when it has no way to go.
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

/// The way closest to the wanted one that goes into none of the surfaces with these normals.
fn way_between(wanted: Vector, normals: &[Vector]) -> Vector {
    const ROUNDS: usize = 32;
    let mut pushes = vec![0.0; normals.len()];
    let mut way = wanted;
    for _ in 0..ROUNDS {
        for (push, normal) in pushes.iter_mut().zip(normals) {
            let needed = Real::max(*push - way.dot(*normal), 0.0);
            way += *normal * (needed - *push);
            *push = needed;
        }
    }
    way
}

/// How flat the ground is that several slopes make together, as the height of its normal: 1 in a pit, and in a ditch
/// as flat as the ditch runs.
pub(crate) fn flatness_of(normals: &[Vector]) -> Real {
    let fall = way_between(-Vector::Y, normals);
    (Vector::Y + fall).normalize_or_zero().y
}
