//! The eleven limbs of a ragdoll and their joints, in the T pose: +Y is up, -Z is forward, +X is right.

use crate::rapier::prelude::*;

pub const LIMB_COUNT: usize = 11;

pub const HIPS: usize = 0;
pub const CHEST: usize = 1;
pub const HEAD: usize = 2;
pub const LEFT_UPPER_ARM: usize = 3;
pub const LEFT_LOWER_ARM: usize = 4;
pub const RIGHT_UPPER_ARM: usize = 5;
pub const RIGHT_LOWER_ARM: usize = 6;
pub const LEFT_UPPER_LEG: usize = 7;
pub const LEFT_LOWER_LEG: usize = 8;
pub const RIGHT_UPPER_LEG: usize = 9;
pub const RIGHT_LOWER_LEG: usize = 10;

pub const TOTAL_MASS_KG: Real = 75.0;
pub const FRICTION: Real = 0.68;
pub const RESTITUTION: Real = 0.06;
pub const LINEAR_DAMPING_PER_SEC: Real = 0.10;
pub const ANGULAR_DAMPING_PER_SEC: Real = 0.50;
pub const JOINT_FRICTION_NM: Real = 1.5;
pub const HINGE_FRICTION_NM: Real = 0.975;
pub const HINGE_MIN_DEG: Real = -3.0;

#[derive(Clone, Copy, Debug)]
pub enum JointKind {
    /// The child axis stays inside a cone around the parent axis and turns about itself up to the twist limit.
    SwingTwist {
        cone_deg: Real,
        twist_deg: Real,
    },
    Hinge {
        max_bend_deg: Real,
    },
}

#[derive(Clone, Copy, Debug)]
pub struct LimbJoint {
    pub parent: usize,
    pub kind: JointKind,
    pub parent_axis: [Real; 3],
    pub child_axis: [Real; 3],
    pub secondary_axis: [Real; 3],
}

#[derive(Clone, Copy, Debug)]
pub struct Limb {
    pub start: [Real; 3],
    pub end: [Real; 3],
    pub mass_share: Real,
    pub radius: Real,
    pub joint: Option<LimbJoint>,
}

const UP: [Real; 3] = [0.0, 1.0, 0.0];
const DOWN: [Real; 3] = [0.0, -1.0, 0.0];
const FORWARD: [Real; 3] = [0.0, 0.0, -1.0];
const RIGHT: [Real; 3] = [1.0, 0.0, 0.0];
const LEFT: [Real; 3] = [-1.0, 0.0, 0.0];

const fn swing_twist(
    parent: usize,
    limits_deg: (Real, Real),
    parent_axis: [Real; 3],
    child_axis: [Real; 3],
) -> LimbJoint {
    let kind = JointKind::SwingTwist { cone_deg: limits_deg.0, twist_deg: limits_deg.1 };
    LimbJoint { parent, kind, parent_axis, child_axis, secondary_axis: FORWARD }
}

const fn hinge(parent: usize, max_bend_deg: Real, axis: [Real; 3], secondary_axis: [Real; 3]) -> LimbJoint {
    let kind = JointKind::Hinge { max_bend_deg };
    LimbJoint { parent, kind, parent_axis: axis, child_axis: axis, secondary_axis }
}

const fn limb(start: [Real; 3], end: [Real; 3], mass_share: Real, radius: Real, joint: Option<LimbJoint>) -> Limb {
    Limb { start, end, mass_share, radius, joint }
}

const SPINE: [Real; 3] = [0.0, 0.990_268_07, -0.139_173_1];
const THIGH: [Real; 3] = [0.0, -0.906_307_8, -0.422_618_26];
const LEFT_SHOULDER: [Real; 3] = [-0.766_044_44, -0.642_787_6, 0.0];
const RIGHT_SHOULDER: [Real; 3] = [0.766_044_44, -0.642_787_6, 0.0];

/// A parent stands before its children.
pub const LIMBS: [Limb; LIMB_COUNT] = [
    limb([0.0, 0.94, 0.0], [0.0, 1.18, 0.0], 0.20, 0.135, None),
    limb([0.0, 1.18, 0.0], [0.0, 1.50, 0.0], 0.26, 0.145, Some(swing_twist(HIPS, (32.0, 22.0), SPINE, UP))),
    limb([0.0, 1.50, 0.0], [0.0, 1.72, 0.0], 0.08, 0.105, Some(swing_twist(CHEST, (36.0, 35.0), UP, UP))),
    limb(
        [-0.18, 1.44, 0.0],
        [-0.46, 1.44, 0.0],
        0.05,
        0.055,
        Some(swing_twist(CHEST, (90.0, 42.0), LEFT_SHOULDER, LEFT)),
    ),
    limb([-0.46, 1.44, 0.0], [-0.72, 1.44, 0.0], 0.03, 0.048, Some(hinge(LEFT_UPPER_ARM, 132.0, DOWN, LEFT))),
    limb(
        [0.18, 1.44, 0.0],
        [0.46, 1.44, 0.0],
        0.05,
        0.055,
        Some(swing_twist(CHEST, (90.0, 42.0), RIGHT_SHOULDER, RIGHT)),
    ),
    limb([0.46, 1.44, 0.0], [0.72, 1.44, 0.0], 0.03, 0.048, Some(hinge(RIGHT_UPPER_ARM, 132.0, UP, RIGHT))),
    limb([-0.10, 0.92, 0.0], [-0.10, 0.50, 0.0], 0.09, 0.078, Some(swing_twist(HIPS, (50.0, 35.0), THIGH, DOWN))),
    limb([-0.10, 0.50, 0.0], [-0.10, 0.08, 0.0], 0.06, 0.062, Some(hinge(LEFT_UPPER_LEG, 110.0, LEFT, DOWN))),
    limb([0.10, 0.92, 0.0], [0.10, 0.50, 0.0], 0.09, 0.078, Some(swing_twist(HIPS, (50.0, 35.0), THIGH, DOWN))),
    limb([0.10, 0.50, 0.0], [0.10, 0.08, 0.0], 0.06, 0.062, Some(hinge(RIGHT_UPPER_LEG, 110.0, LEFT, DOWN))),
];

pub fn vector(v: [Real; 3]) -> Vector {
    Vector::new(v[0], v[1], v[2])
}

impl Limb {
    pub fn mass_kg(&self) -> Real {
        (TOTAL_MASS_KG * self.mass_share).max(0.5)
    }

    /// From the limb's start to its end, in the limb's own space.
    pub fn span(&self) -> Vector {
        vector(self.end) - vector(self.start)
    }

    /// The two ends of the capsule's inner line and its radius, in the limb's own space.
    pub fn capsule(&self) -> (Vector, Vector, Real) {
        let span = self.span();
        let half = (0.5 * (span.length() - 2.0 * self.radius)).max(0.008);
        let along = span.normalize() * half;
        (span * 0.5 - along, span * 0.5 + along, self.radius)
    }

    /// Where the limb hangs on its parent, in the parent's own space.
    pub fn anchor_in_parent(&self, joint: &LimbJoint) -> Vector {
        vector(self.start) - vector(LIMBS[joint.parent].start)
    }
}

impl LimbJoint {
    /// X runs along the joint's axis: the twist axis or the hinge.
    pub fn parent_frame(&self) -> Rotation {
        frame_along(vector(self.parent_axis), vector(self.secondary_axis))
    }

    pub fn child_frame(&self) -> Rotation {
        frame_along(vector(self.child_axis), vector(self.secondary_axis))
    }
}

fn frame_along(axis: Vector, secondary: Vector) -> Rotation {
    let x = axis.normalize();
    let y = (secondary - x * secondary.dot(x)).normalize();
    Rotation::from_mat3(&Matrix::from_cols(x, y, x.cross(y)))
}

/// Limbs that overlap when the body stands or lies normally, besides every parent with its child.
const NEVER_COLLIDE: [(usize, usize); 5] = [
    (HIPS, HEAD),
    (LEFT_UPPER_LEG, RIGHT_UPPER_LEG),
    (HIPS, LEFT_UPPER_ARM),
    (HIPS, RIGHT_UPPER_ARM),
    (LEFT_UPPER_ARM, RIGHT_UPPER_ARM),
];

pub fn limbs_collide(a: usize, b: usize) -> bool {
    let (first, second) = (a.min(b), a.max(b));
    let jointed = LIMBS[second].joint.is_some_and(|joint| joint.parent == first);
    first != second && !jointed && !NEVER_COLLIDE.contains(&(first, second))
}
