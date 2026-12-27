//! What is wrong with a fall: joints apart, limbs bent too far, limbs in the ground, a body that never lies still.

use crate::humanoid::{HINGE_MIN_DEG, JointKind, LIMB_COUNT, LIMBS, vector};
use crate::ragdoll::FallPoses;
use crate::rapier::parry::query;
use crate::rapier::prelude::*;
use crate::starts::{Fall, TICKS_PER_SEC};

/// All samples of all falls, so that one unlucky fall does not decide.
#[derive(Default)]
pub struct Faults {
    pub joint_gap_mm: Vec<Real>,
    pub bent_too_far_deg: Vec<Real>,
    pub in_ground_mm: Vec<Real>,
    pub settle_sec: Vec<Real>,
    /// Speed over the last two seconds, when the body should lie still.
    pub late_speed_mm_per_sec: Vec<Real>,
}

pub fn quantile(samples: &[Real], share: Real) -> Real {
    let mut sorted = samples.to_vec();
    sorted.sort_by(Real::total_cmp);
    sorted.get(((sorted.len() as Real - 1.0) * share) as usize).copied().unwrap_or(Real::NAN)
}

impl Faults {
    pub fn header() -> &'static str {
        "joint gap mm p50/p99/max  | past limit deg p99/max | in ground mm p99/max | settled s p50/p90 | late mm/s p50/max"
    }

    pub fn row(&self) -> String {
        let q = quantile;
        format!(
            "{:7.2} {:7.2} {:8.2}  | {:8.2} {:8.2}      | {:7.1} {:7.1}      | {:6.2} {:6.2}     | {:6.1} {:7.1}",
            q(&self.joint_gap_mm, 0.5),
            q(&self.joint_gap_mm, 0.99),
            q(&self.joint_gap_mm, 1.0),
            q(&self.bent_too_far_deg, 0.99),
            q(&self.bent_too_far_deg, 1.0),
            q(&self.in_ground_mm, 0.99),
            q(&self.in_ground_mm, 1.0),
            q(&self.settle_sec, 0.5),
            q(&self.settle_sec, 0.9),
            q(&self.late_speed_mm_per_sec, 0.5),
            q(&self.late_speed_mm_per_sec, 1.0),
        )
    }

    pub fn all(falls: Vec<Self>) -> Self {
        falls.into_iter().fold(Self::default(), |mut all, fall| {
            all.joint_gap_mm.extend(fall.joint_gap_mm);
            all.bent_too_far_deg.extend(fall.bent_too_far_deg);
            all.in_ground_mm.extend(fall.in_ground_mm);
            all.settle_sec.extend(fall.settle_sec);
            all.late_speed_mm_per_sec.extend(fall.late_speed_mm_per_sec);
            all
        })
    }

    pub fn of(fall: &Fall, poses: &FallPoses) -> Self {
        let mut faults = Self::default();
        for limbs in poses {
            faults.add_joints(limbs);
            faults.in_ground_mm.push(1000.0 * depth_in_ground(fall, limbs));
        }
        let speeds: Vec<Real> = poses.windows(2).map(|pair| body_speed(&pair[0], &pair[1])).collect();
        faults.settle_sec.push(settle_sec(&speeds));
        let late = &speeds[speeds.len() - 2 * TICKS_PER_SEC..];
        faults.late_speed_mm_per_sec.push(1000.0 * late.iter().sum::<Real>() / late.len() as Real);
        faults
    }

    fn add_joints(&mut self, limbs: &[Pose; LIMB_COUNT]) {
        for limb in 1..LIMB_COUNT {
            let state = joint_state(limbs, limb);
            self.joint_gap_mm.push(state.gap_mm);
            self.bent_too_far_deg.push(state.past_limit_deg);
        }
    }
}

#[derive(Clone, Copy, Debug)]
pub struct JointState {
    pub gap_mm: Real,
    /// The hinge's angle or the twist.
    pub around_axis_deg: Real,
    /// Between the child's axis and the parent's.
    pub off_axis_deg: Real,
    pub past_limit_deg: Real,
}

/// The joint between a limb and its parent. The hips have none.
pub fn joint_state(limbs: &[Pose; LIMB_COUNT], index: usize) -> JointState {
    let limb = &LIMBS[index];
    let joint = limb.joint.as_ref().expect("the hips have no joint");
    let parent = limbs[joint.parent];
    let gap = parent.transform_point(limb.anchor_in_parent(joint)) - limbs[index].translation;

    let parent_frame = parent.rotation * joint.parent_frame();
    let turn = (parent_frame.inverse() * limbs[index].rotation * joint.child_frame()).normalize();
    let around_axis_deg = wrapped_deg(2.0 * turn.x.atan2(turn.w));
    let off_axis_deg = (turn * Vector::X).dot(Vector::X).clamp(-1.0, 1.0).acos().to_degrees();
    let past = |low: Real, high: Real| (low - around_axis_deg).max(around_axis_deg - high).max(0.0);
    let past_limit_deg = match joint.kind {
        JointKind::Hinge { max_bend_deg } => off_axis_deg.max(past(HINGE_MIN_DEG, max_bend_deg)),
        JointKind::SwingTwist { cone_deg, twist_deg } => (off_axis_deg - cone_deg).max(past(-twist_deg, twist_deg)),
    };
    JointState { gap_mm: 1000.0 * gap.length(), around_axis_deg, off_axis_deg, past_limit_deg }
}

fn wrapped_deg(radians: Real) -> Real {
    let degrees = radians.to_degrees();
    degrees - 360.0 * (degrees / 360.0).round()
}

pub fn depth_in_ground(fall: &Fall, limbs: &[Pose; LIMB_COUNT]) -> Real {
    let mut deepest: Real = 0.0;
    for (limb, pose) in LIMBS.iter().zip(limbs) {
        let (from, to, radius) = limb.capsule();
        let capsule = Capsule::new(from, to, radius);
        for ground in &fall.boxes {
            let cuboid = Cuboid::new(ground.half_extents);
            let contact = query::contact(pose, &capsule, &Pose::from_translation(ground.center), &cuboid, 0.0);
            if let Ok(Some(contact)) = contact {
                deepest = deepest.max(-contact.dist);
            }
        }
    }
    deepest
}

/// Root mean square speed over the mass, m/s: the middle and both ends of every limb.
fn body_speed(before: &[Pose; LIMB_COUNT], after: &[Pose; LIMB_COUNT]) -> Real {
    let mut sum = 0.0;
    for (index, limb) in LIMBS.iter().enumerate() {
        let points = [Vector::ZERO, limb.span() * 0.5, limb.span()];
        let squared =
            points.map(|p| (after[index].transform_point(p) - before[index].transform_point(p)).length_squared());
        sum += limb.mass_share * squared.iter().sum::<Real>() / 3.0;
    }
    sum.sqrt() * TICKS_PER_SEC as Real
}

/// When the body has been slower than 0.2 m/s for half a second; the fall's whole length if it never is.
fn settle_sec(speeds: &[Real]) -> Real {
    let mut still = 0;
    for (tick, speed) in speeds.iter().enumerate() {
        still = if *speed <= 0.2 { still + 1 } else { 0 };
        if tick * 10 >= 6 * TICKS_PER_SEC && still * 2 >= TICKS_PER_SEC {
            return tick as Real / TICKS_PER_SEC as Real;
        }
    }
    speeds.len() as Real / TICKS_PER_SEC as Real
}

/// The poses the Jolt program wrote: position and turn (x, y, z, w) of every limb, tick by tick, as f32.
pub fn read_poses(bytes: &[u8], falls: usize) -> Vec<FallPoses> {
    let numbers: Vec<Real> =
        bytes.as_chunks::<4>().0.iter().map(|four| Real::from(f32::from_le_bytes(*four))).collect();
    let ticks: FallPoses = numbers
        .as_chunks::<{ 7 * LIMB_COUNT }>()
        .0
        .iter()
        .map(|tick| {
            std::array::from_fn(|limb| {
                let n = &tick[limb * 7..];
                Pose::from_parts(vector([n[0], n[1], n[2]]), Rotation::from_xyzw(n[3], n[4], n[5], n[6]))
            })
        })
        .collect();
    ticks.chunks_exact(ticks.len() / falls).map(<[_]>::to_vec).collect()
}
