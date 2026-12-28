//! The example poses that the folds of cloth are cooked for, and how much of each a pose is.

use std::sync::LazyLock;

use plana_core::math::{Mat3, Quat, Vec3, shortest_arc_rotation};

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum BodySide {
    Left,
    Right,
}

impl BodySide {
    pub const BOTH: [Self; 2] = [Self::Left, Self::Right];

    /// Between a side and the right one; its own reverse.
    pub fn mirror(self, turn: Quat) -> Quat {
        match self {
            Self::Left => Quat::from_xyzw(turn.x, -turn.y, -turn.z, turn.w),
            Self::Right => turn,
        }
    }

    pub fn mirror_direction(self, direction: Vec3) -> Vec3 {
        match self {
            Self::Left => direction * Vec3::new(-1.0, 1.0, 1.0),
            Self::Right => direction,
        }
    }
}

/// Angles are in degrees. Joints that fold the same cloth are bent together in one example: added up, their folds would
/// make a grid.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum FoldPose {
    /// The arms hang and all else is straight. The other examples differ from it in what they name.
    Rest,
    /// The upper arm points along one of `UPPER_ARM_DIRECTIONS`.
    UpperArm(usize),
    UpperArmTurn(i16),
    /// The forearm bends to the front, or toward the body for 90 degrees `inward`.
    Elbow {
        bend: i16,
        inward: i16,
        turn: i16,
    },
    ForearmTurn(i16),
    /// The hips against the chest.
    Waist {
        lean: i16,
        twist: i16,
    },
    WaistAside {
        lean: i16,
        aside: i16,
    },
    Knee(i16),
    Foot(i16),
}

/// Where folds of two groups meet, the stronger ones win: cloth has slack for one set of folds.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(u8)]
pub enum FoldGroup {
    Rest = 0,
    UpperArm = 1,
    UpperArmTurn = 2,
    Forearm = 3,
    Waist = 4,
    WaistAside = 5,
    Knee = 6,
    Foot = 7,
}

/// What the garment covers.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct FoldParts {
    pub arms_and_waist: bool,
    pub legs: bool,
}

/// Right, up and back, of the right arm.
const HANGING: Vec3 = Vec3::new(0.3746, -0.9272, 0.0);
/// In chains of neighbors: see `fold_chains`.
const UPPER_ARM_DIRECTIONS: [&[Vec3]; 8] = [
    &[Vec3::new(0.0, -1.0, -0.05), Vec3::new(-0.45, -0.8, -0.4)],
    &[
        Vec3::new(0.8, -0.6, 0.0),
        Vec3::new(1.0, 0.0, 0.0),
        Vec3::new(0.75, 0.66, 0.0),
    ],
    &[
        Vec3::new(0.15, 0.75, -0.66),
        Vec3::new(0.1, 1.0, -0.05),
        Vec3::new(-0.45, 0.85, -0.3),
    ],
    &[
        Vec3::new(0.2, -0.7, -0.7),
        Vec3::new(0.15, 0.0, -1.0),
        Vec3::new(-0.65, -0.1, -0.75),
    ],
    &[Vec3::new(0.25, -0.75, 0.62), Vec3::new(0.45, -0.2, 0.87)],
    &[Vec3::new(-0.4, -0.75, 0.5)],
    &[Vec3::new(0.62, -0.62, -0.48), Vec3::new(0.75, 0.0, -0.66)],
    &[Vec3::new(0.8, 0.0, 0.6), Vec3::new(0.5, 0.7, 0.5)],
];
/// A hanging arm is never quite straight.
const REST_BEND: i16 = 8;
const BENDS: [i16; 4] = [30, 60, 90, 120];
const INWARD: [i16; 2] = [0, 60];
const FOREARM_TURNS: [i16; 5] = [-60, -30, 0, 30, 60];
const UPPER_ARM_TURNS: [i16; 5] = [-60, -30, 0, 30, 60];
const LEANS: [i16; 3] = [-18, 0, 25];
const TWISTS: [i16; 5] = [-30, -15, 0, 15, 30];
const ASIDE: [i16; 3] = [-18, 0, 18];
const KNEE_BENDS: [i16; 6] = [0, 15, 30, 60, 90, 130];
const FOOT_BENDS: [i16; 3] = [-25, 0, 25];

impl FoldPose {
    pub fn group(self) -> FoldGroup {
        match self {
            Self::Rest => FoldGroup::Rest,
            Self::UpperArm(_) => FoldGroup::UpperArm,
            Self::UpperArmTurn(_) => FoldGroup::UpperArmTurn,
            Self::Elbow { .. } | Self::ForearmTurn(_) => FoldGroup::Forearm,
            Self::Waist { .. } => FoldGroup::Waist,
            Self::WaistAside { .. } => FoldGroup::WaistAside,
            Self::Knee(_) => FoldGroup::Knee,
            Self::Foot(_) => FoldGroup::Foot,
        }
    }

    /// Whether the left and the right limb each have their own share.
    pub fn has_sides(self) -> bool {
        !matches!(
            self.group(),
            FoldGroup::Rest | FoldGroup::Waist | FoldGroup::WaistAside
        )
    }

    /// How far the right upper arm is turned from pointing to the right.
    pub fn upper_arm_turn(self) -> Quat {
        let hang = shortest_arc_rotation(Vec3::X, HANGING.normalize());
        match self {
            Self::UpperArm(index) => {
                shortest_arc_rotation(HANGING.normalize(), upper_arm_direction(index)) * hang
            }
            Self::UpperArmTurn(turn) => {
                Quat::from_axis_angle(HANGING.normalize(), radians(turn)) * hang
            }
            _ => hang,
        }
    }

    /// How far the right forearm is turned from going on along an upper arm that points to the right.
    pub fn forearm_turn(self) -> Quat {
        let (bend, inward, turn) = match self {
            Self::Elbow { bend, inward, turn } => (bend, inward, turn),
            Self::ForearmTurn(turn) => (REST_BEND, 0, turn),
            _ => (REST_BEND, 0, 0),
        };
        let (sin, cos) = radians(inward).sin_cos();
        Quat::from_axis_angle(Vec3::new(0.0, cos, -sin), radians(bend))
            * Quat::from_rotation_x(radians(turn))
    }

    /// The turn of the hips against the chest, as an axis times the angle in radians.
    pub fn waist_turn(self) -> Vec3 {
        let (lean, twist, aside) = match self {
            Self::Waist { lean, twist } => (lean, twist, 0),
            Self::WaistAside { lean, aside } => (lean, 0, aside),
            _ => (0, 0, 0),
        };
        Vec3::new(radians(lean), radians(twist), radians(aside))
    }

    pub fn knee_turn(self) -> Quat {
        let bend = if let Self::Knee(bend) = self { bend } else { 0 };
        Quat::from_rotation_x(-radians(bend))
    }

    pub fn foot_turn(self) -> Quat {
        let bend = if let Self::Foot(bend) = self { bend } else { 0 };
        Quat::from_rotation_x(radians(bend))
    }
}

fn radians(degrees: i16) -> f32 {
    f32::from(degrees).to_radians()
}

fn upper_arm_direction(index: usize) -> Vec3 {
    let mut directions = UPPER_ARM_DIRECTIONS.iter().copied().flatten();
    directions.nth(index).unwrap_or(&HANGING).normalize()
}

/// The examples, `Rest` first. Each one of a chain is solved from the folds of the one before it, so that folds stay
/// where they are and only grow from pose to pose.
pub fn fold_chains(parts: FoldParts) -> Vec<Vec<FoldPose>> {
    // From 0 up, and from 0 down.
    let outward = |angles: &[i16]| {
        let up: Vec<i16> = angles.iter().copied().filter(|&angle| angle > 0).collect();
        let down = angles.iter().rev().copied().filter(|&angle| angle < 0);
        [up, down.collect()]
    };
    let mut chains = vec![vec![FoldPose::Rest]];
    if parts.arms_and_waist {
        for inward in INWARD {
            for turn in FOREARM_TURNS {
                let bent = |bend| FoldPose::Elbow { bend, inward, turn };
                chains.push(BENDS.map(bent).to_vec());
            }
        }
        chains.extend(
            outward(&FOREARM_TURNS)
                .map(|turns| turns.into_iter().map(FoldPose::ForearmTurn).collect()),
        );
        chains.extend(
            outward(&UPPER_ARM_TURNS)
                .map(|turns| turns.into_iter().map(FoldPose::UpperArmTurn).collect()),
        );
        let mut first = 0;
        for directions in UPPER_ARM_DIRECTIONS {
            let next = first + directions.len();
            chains.push((first..next).map(FoldPose::UpperArm).collect());
            first = next;
        }
        for lean in LEANS {
            let [mut left, right] = outward(&TWISTS);
            if lean != 0 {
                left.insert(0, 0);
            }
            chains.extend([left, right].map(|twists| {
                let twisted = |twist| FoldPose::Waist { lean, twist };
                twists.into_iter().map(twisted).collect()
            }));
            chains.extend(outward(&ASIDE).map(|angles| {
                let leaning = |aside| FoldPose::WaistAside { lean, aside };
                angles.into_iter().map(leaning).collect()
            }));
        }
    }
    if parts.legs {
        let bent = |bends: &[i16], pose: fn(i16) -> FoldPose| -> Vec<Vec<FoldPose>> {
            let bends = bends.iter().filter(|&&bend| bend != 0);
            bends.map(|&bend| vec![pose(bend)]).collect()
        };
        chains.extend(bent(&KNEE_BENDS, FoldPose::Knee));
        chains.extend(bent(&FOOT_BENDS, FoldPose::Foot));
    }
    chains
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct FoldExample {
    pub pose: FoldPose,
    /// For poses of limbs: the limb whose folds it holds.
    pub side: Option<BodySide>,
}

pub fn fold_examples(parts: FoldParts) -> Vec<FoldExample> {
    let poses = fold_chains(parts).into_iter().flatten();
    poses
        .flat_map(|pose| {
            let sides = if pose.has_sides() {
                BodySide::BOTH.map(Some).to_vec()
            } else {
                vec![None]
            };
            sides
                .into_iter()
                .map(move |side| FoldExample { pose, side })
        })
        .collect()
}

/// How far the bones of a character are turned from where its mesh rests, and which way its arms point there.
pub struct ArmTurns {
    pub chest: Quat,
    pub upper: Quat,
    pub lower: Quat,
    pub rest_upper_direction: Vec3,
    pub rest_lower_direction: Vec3,
}

pub struct LegTurns {
    pub upper: Quat,
    pub lower: Quat,
    pub foot: Quat,
}

/// Collects the examples that make up a pose. What is left of the weights of a group is the rest pose.
pub struct PoseWeights<'a> {
    examples: &'a [FoldExample],
    pub weights: Vec<f32>,
}

impl<'a> PoseWeights<'a> {
    pub fn new(examples: &'a [FoldExample]) -> Self {
        let mut found = Self {
            examples,
            weights: vec![0.0; examples.len()],
        };
        found.add(FoldPose::Rest, None, 1.0);
        found
    }

    fn add(&mut self, pose: FoldPose, side: Option<BodySide>, weight: f32) {
        let example = FoldExample { pose, side };
        if let Some(index) = self.examples.iter().position(|known| *known == example) {
            self.weights[index] += weight;
        }
    }

    pub fn add_arm(&mut self, side: BodySide, turns: &ArmTurns) {
        let straighten = |direction| {
            shortest_arc_rotation(side.mirror_direction(direction).normalize(), Vec3::X)
        };
        let from_right = straighten(turns.rest_upper_direction).inverse();
        let upper = side.mirror(turns.chest.inverse() * turns.upper) * from_right;
        let lower = side.mirror(turns.upper.inverse() * turns.lower);
        let forearm =
            from_right.inverse() * lower * straighten(turns.rest_lower_direction).inverse();
        self.add_forearm(side, forearm);
        self.add_upper_arm(side, upper);
    }

    fn add_forearm(&mut self, side: BodySide, forearm: Quat) {
        /// Below this bend the direction of the bend means nothing.
        const CLEAR_BEND_DEG: f32 = 30.0;
        let (bend, turn_deg) = split_turn(forearm, Vec3::X);
        let bend = turn_vector_deg(bend);
        let bend_deg = bend.y.hypot(bend.z);
        let inward_deg = (-bend.z).max(0.0).atan2(bend.y.max(1e-3)).to_degrees();
        let inward_deg = inward_deg * (bend_deg / CLEAR_BEND_DEG).min(1.0);
        let bends = [&[REST_BEND], BENDS.as_slice()].concat();
        for (inward, inward_share) in between(inward_deg, &INWARD) {
            for (turn, turn_share) in between(turn_deg, &FOREARM_TURNS) {
                for (bend, bend_share) in between(bend_deg, &bends) {
                    let pose = if bend == REST_BEND {
                        FoldPose::ForearmTurn(turn)
                    } else {
                        FoldPose::Elbow { bend, inward, turn }
                    };
                    self.add(pose, Some(side), inward_share * turn_share * bend_share);
                }
            }
        }
    }

    fn add_upper_arm(&mut self, side: BodySide, upper: Quat) {
        /// An arm this far from hanging has no folds by its turn that the example knows.
        const TURN_REACH_DEG: f32 = 60.0;
        let hanging = HANGING.normalize();
        let from_hanging = upper * FoldPose::Rest.upper_arm_turn().inverse();
        let (_, turn_deg) = split_turn(from_hanging, hanging);
        let direction = (from_hanging * hanging).normalize();
        for (index, share) in directions_around(direction) {
            if let Some(index) = index {
                self.add(FoldPose::UpperArm(index), Some(side), share);
            }
        }
        let raised_deg = direction.angle_between(hanging).to_degrees();
        let share = (1.0 - raised_deg / TURN_REACH_DEG).max(0.0);
        for (turn, turn_share) in between(turn_deg, &UPPER_ARM_TURNS) {
            self.add(FoldPose::UpperArmTurn(turn), Some(side), share * turn_share);
        }
    }

    pub fn add_waist(&mut self, chest: Quat, hips: Quat) {
        let turn_deg = turn_vector_deg(chest.inverse() * hips);
        for (lean, lean_share) in between(turn_deg.x, &LEANS) {
            for (twist, share) in between(turn_deg.y, &TWISTS) {
                self.add(FoldPose::Waist { lean, twist }, None, lean_share * share);
            }
            for (aside, share) in between(turn_deg.z, &ASIDE) {
                self.add(
                    FoldPose::WaistAside { lean, aside },
                    None,
                    lean_share * share,
                );
            }
        }
    }

    pub fn add_leg(&mut self, side: BodySide, turns: &LegTurns) {
        let knee_deg = -turn_vector_deg(turns.upper.inverse() * turns.lower).x;
        let foot_deg = turn_vector_deg(turns.lower.inverse() * turns.foot).x;
        for (bend, share) in between(knee_deg, &KNEE_BENDS) {
            self.add(FoldPose::Knee(bend), Some(side), share);
        }
        for (bend, share) in between(foot_deg, &FOOT_BENDS) {
            self.add(FoldPose::Foot(bend), Some(side), share);
        }
    }
}

/// The axis times the angle, of the shorter way.
fn turn_vector_deg(turn: Quat) -> Vec3 {
    let shorter = if turn.w < 0.0 { -turn } else { turn };
    shorter.to_scaled_axis() * 1.0_f32.to_degrees()
}

/// Splits a rotation into a swing of the axis and the degrees of a turn about the axis before it.
fn split_turn(rotation: Quat, axis: Vec3) -> (Quat, f32) {
    let swing = shortest_arc_rotation(axis, (rotation * axis).normalize());
    let turn = turn_vector_deg(swing.inverse() * rotation);
    (swing, turn.dot(axis))
}

/// The two neighbors of a value and their shares. Past the ends it is the last one.
fn between(value: f32, known: &[i16]) -> [(i16, f32); 2] {
    let last = known.len() - 1;
    let above = known
        .iter()
        .position(|&angle| f32::from(angle) >= value)
        .unwrap_or(last)
        .max(1);
    let (low, high) = (known[above - 1], known[above]);
    let share = (value - f32::from(low)) / f32::from(high - low);
    let share = share.clamp(0.0, 1.0);
    [(low, 1.0 - share), (high, share)]
}

/// The triangles between neighboring directions. None is the hanging arm.
static DIRECTION_TRIANGLES: LazyLock<Vec<([Option<usize>; 3], Mat3)>> = LazyLock::new(|| {
    let count = UPPER_ARM_DIRECTIONS.iter().copied().flatten().count();
    let points: Vec<_> = (0..count)
        .map(|index| (Some(index), upper_arm_direction(index)))
        .chain([(None, HANGING.normalize())])
        .collect();
    let mut triangles = Vec::new();
    for (index, &(a, a_direction)) in points.iter().enumerate() {
        for (other, &(b, b_direction)) in points.iter().enumerate().skip(index + 1) {
            for &(c, c_direction) in &points[other + 1..] {
                let normal = (b_direction - a_direction).cross(c_direction - a_direction);
                let heights = points
                    .iter()
                    .map(|(_, point)| (*point - a_direction).dot(normal));
                let is_outside = heights.clone().all(|height| height < 1e-7)
                    || heights.clone().all(|height| height > -1e-7);
                if is_outside {
                    let corners = Mat3::from_cols(a_direction, b_direction, c_direction);
                    triangles.push(([a, b, c], corners.inverse()));
                }
            }
        }
    }
    triangles
});

fn directions_around(direction: Vec3) -> [(Option<usize>, f32); 3] {
    let shares_in =
        |(corners, to_shares): &([Option<usize>; 3], Mat3)| (*corners, *to_shares * direction);
    let nearest = DIRECTION_TRIANGLES
        .iter()
        .map(shares_in)
        .max_by(|(_, a), (_, b)| a.min_element().total_cmp(&b.min_element()));
    let (corners, shares) = nearest.unwrap_or(([None; 3], Vec3::X));
    let shares = shares.max(Vec3::ZERO);
    let shares = shares / shares.element_sum();
    [0, 1, 2].map(|corner| (corners[corner], shares[corner]))
}
