//! Bends an arm or a leg so that its end reaches a point, and turns a head toward one.

use plana_core::math::{Quat, Vec3, safe_normalize, shortest_arc_rotation, yaw_rad_of};

use crate::pose::{PoseEdit, bind_model_rotation};

/// Positions and directions are in the space of the model.
#[derive(Clone, Copy, Debug)]
pub struct TwoBoneIk {
    pub root: u32,
    pub mid: u32,
    pub end: u32,
    pub target: Vec3,
    pub bend: Bend,
    pub end_goal: EndGoal,
    pub weight: f32,
}

/// Which way the middle joint points.
#[derive(Clone, Copy, Debug, PartialEq)]
pub enum Bend {
    Toward(Vec3),
    /// Where the pose bends; a straight limb bends forward from its bind pose.
    AsPosed,
}

/// What the end joint does once it is at the target.
#[derive(Clone, Copy, Debug, PartialEq)]
pub enum EndGoal {
    /// Turns along with the limb.
    Follow,
    Rotation(Quat),
    /// Keeps its animated rotation, tilted until its up axis follows this normal.
    TiltTo(Vec3),
}

/// The positions are in the space of the model.
#[derive(Clone, Copy, Debug)]
pub struct LookAtIk {
    pub upper_chest: Option<u32>,
    pub neck: Option<u32>,
    pub head: u32,
    pub eyes: [Option<u32>; 2],
    pub target: Vec3,
    pub weight: f32,
    pub max_yaw_rad: f32,
    pub max_pitch_rad: f32,
    /// How the head stands in the T pose; that of the bind pose if `None`.
    pub head_t_pose_rotation: Option<Quat>,
}

const MIN_WEIGHT: f32 = 1e-4;

/// A knee closer than this to the hip-ankle line points nowhere: the pole direction decides instead of the pose.
const STRAIGHT_KNEE_OFFSET_M: f32 = 0.03;

struct Limb {
    root: Vec3,
    upper: Vec3,
    lower: Vec3,
    upper_length: f32,
    lower_length: f32,
}

impl Limb {
    fn of(ik: &TwoBoneIk, pose: &PoseEdit) -> Self {
        let root = pose.model_position(ik.root);
        let mid = pose.model_position(ik.mid);
        let (upper, lower) = (mid - root, pose.model_position(ik.end) - mid);
        Self {
            root,
            upper,
            lower,
            upper_length: upper.length(),
            lower_length: lower.length(),
        }
    }

    /// The angle at the middle joint when the ends are this far apart.
    fn mid_angle_rad(&self, end_distance: f32) -> f32 {
        interior_angle_rad(self.upper_length, self.lower_length, end_distance)
    }
}

pub fn solve_two_bone_ik(ik: &TwoBoneIk, pose: &mut PoseEdit) {
    const MIN_LENGTH: f32 = 1e-4;
    let limb = Limb::of(ik, pose);
    let to_target = ik.target - limb.root;
    let target_distance = to_target.length();
    let posed_distance = (limb.upper + limb.lower).length();
    let shortest = limb.upper_length.min(limb.lower_length);
    if ik.weight <= MIN_WEIGHT || shortest.min(posed_distance).min(target_distance) <= MIN_LENGTH {
        return;
    }
    let animated_end_rotation = pose.model_rotation(ik.end);
    let min_reach = (limb.upper_length - limb.lower_length).abs() + 1e-3;
    let max_reach = min_reach.max(limb.upper_length + limb.lower_length - 1e-3);
    let reached_distance = target_distance.clamp(min_reach, max_reach);
    match ik.bend {
        Bend::AsPosed => reach_as_posed(ik, &limb, reached_distance, pose),
        Bend::Toward(pole) => {
            let bend_rad =
                limb.mid_angle_rad(posed_distance) - limb.mid_angle_rad(reached_distance);
            let pole_axis = safe_normalize(pole.cross(to_target), Vec3::NEG_X);
            let bend_axis = safe_normalize(
                limb.upper.cross(limb.lower)
                    + pole_axis * (STRAIGHT_KNEE_OFFSET_M * limb.lower_length),
                pole_axis,
            );
            let local_axis = pose.model_rotation(ik.mid).inverse() * bend_axis;
            let bent = pose.local(ik.mid).rotation * Quat::from_axis_angle(local_axis, bend_rad);
            pose.blend_local_rotation(ik.mid, bent.normalize(), ik.weight);

            let swing = rotation_between(pose.model_position(ik.end) - limb.root, to_target);
            let swung_upper = swing * (pose.model_position(ik.mid) - limb.root);
            let twist = pole_twist(swung_upper, pole, to_target / target_distance);
            let root_rotation = (twist * swing * pose.model_rotation(ik.root)).normalize();
            let local_rotation = pose.to_local_rotation(ik.root, root_rotation);
            pose.blend_local_rotation(ik.root, local_rotation, ik.weight);
        }
    }
    let end_rotation = match ik.end_goal {
        EndGoal::Follow => return,
        EndGoal::Rotation(rotation) => rotation,
        EndGoal::TiltTo(normal) => (tilt_toward(normal) * animated_end_rotation).normalize(),
    };
    let local_rotation = pose.to_local_rotation(ik.end, end_rotation);
    pose.blend_local_rotation(ik.end, local_rotation, ik.weight);
}

/// Turns each bone the shortest way, so neither twists.
fn reach_as_posed(ik: &TwoBoneIk, limb: &Limb, reached_distance: f32, pose: &mut PoseEdit) {
    let reach = (ik.target - limb.root).normalize();
    let posed_reach = (limb.upper + limb.lower).normalize();
    let posed_side = limb.upper - posed_reach * limb.upper.dot(posed_reach);
    let bind_rotation = bind_model_rotation(pose.skeleton(), ik.root);
    let pole = pose.model_rotation(ik.root) * bind_rotation.inverse() * Vec3::NEG_Z;
    // A leg that is nearly straight may point its knee backward a little.
    let against_pole_m = posed_side.dot(pole).min(0.0);
    let side = posed_side + pole * (STRAIGHT_KNEE_OFFSET_M - against_pole_m);
    let unit_side = safe_normalize(side - reach * side.dot(reach), pole);
    let root_rad = interior_angle_rad(limb.upper_length, reached_distance, limb.lower_length);
    let goal_upper = (reach * root_rad.cos() + unit_side * root_rad.sin()) * limb.upper_length;
    turn_bone_toward(pose, ik.root, limb.upper, goal_upper, ik.weight);
    let turned_lower = pose.model_position(ik.end) - pose.model_position(ik.mid);
    let goal_lower = reach * reached_distance - goal_upper;
    turn_bone_toward(pose, ik.mid, turned_lower, goal_lower, ik.weight);
}

fn turn_bone_toward(pose: &mut PoseEdit, joint: u32, bone: Vec3, goal: Vec3, weight: f32) {
    let turned = rotation_between(bone, goal) * pose.model_rotation(joint);
    let local_rotation = pose.to_local_rotation(joint, turned);
    pose.blend_local_rotation(joint, local_rotation, weight);
}

/// The angle between the sides `a` and `b` of a triangle.
fn interior_angle_rad(a: f32, b: f32, opposite: f32) -> f32 {
    ((a * a + b * b - opposite * opposite) / (2.0 * a * b))
        .clamp(-1.0, 1.0)
        .acos()
}

fn rotation_between(from: Vec3, to: Vec3) -> Quat {
    let (from_squared, to_squared) = (from.dot(from), to.dot(to));
    if from_squared <= 1e-10 || to_squared <= 1e-10 {
        Quat::IDENTITY
    } else {
        shortest_arc_rotation(from / from_squared.sqrt(), to / to_squared.sqrt())
    }
}

/// Turns the middle joint about the line to the target until it lies on the pole's side.
fn pole_twist(upper: Vec3, pole: Vec3, to_target: Vec3) -> Quat {
    let knee = upper - to_target * upper.dot(to_target);
    let pole_side = pole - to_target * pole.dot(to_target);
    let twist_rad = to_target
        .dot(knee.cross(pole_side))
        .atan2(knee.dot(pole_side));
    let share = (knee.length() / STRAIGHT_KNEE_OFFSET_M).min(1.0);
    Quat::from_axis_angle(to_target, twist_rad * share)
}

fn tilt_toward(normal: Vec3) -> Quat {
    const MAX_TILT_RAD: f32 = 0.610_865;
    let length_squared = normal.dot(normal);
    if length_squared <= 1e-6 {
        return Quat::IDENTITY;
    }
    let unit_normal = normal / length_squared.sqrt();
    let tilt_rad = Vec3::Y.dot(unit_normal).clamp(-1.0, 1.0).acos();
    let axis = Vec3::Y.cross(unit_normal);
    if tilt_rad <= 1e-4 || axis.dot(axis) <= 1e-8 {
        return Quat::IDENTITY;
    }
    Quat::from_axis_angle(axis.normalize(), tilt_rad.min(MAX_TILT_RAD))
}

/// Turns the chest, the neck, the head and the eyes, each by a share; less and less toward a target behind.
pub fn solve_look_at(ik: &LookAtIk, pose: &mut PoseEdit) {
    const UPPER_CHEST_SHARE: f32 = 0.15;
    const NECK_SHARE: f32 = 0.35;
    const MAX_EYE_YAW_RAD: f32 = 0.21;
    const MAX_EYE_PITCH_RAD: f32 = 0.18;
    const REAR_FADE_RAD: f32 = 0.85;
    let to_target = ik.target - pose.model_position(ik.head);
    let distance = to_target.length();
    if ik.weight <= MIN_WEIGHT || distance <= 0.05 {
        return;
    }
    let direction = to_target / distance;
    let target_yaw_rad = yaw_rad_of(direction);
    let level_length = direction.x.hypot(direction.z);
    let target_pitch_rad = direction.y.atan2(level_length.max(1e-4));
    let max_yaw_rad = ik.max_yaw_rad.clamp(0.05, 2.4);
    let max_pitch_rad = ik.max_pitch_rad.clamp(0.05, 1.45);
    let rear_fade = 1.0 - (target_yaw_rad.abs() - max_yaw_rad) / REAR_FADE_RAD;
    let weight = (ik.weight * rear_fade.clamp(0.0, 1.0)).clamp(0.0, 1.0);
    if weight <= MIN_WEIGHT {
        return;
    }
    let yaw_rad = target_yaw_rad.clamp(-max_yaw_rad, max_yaw_rad);
    let pitch_rad = target_pitch_rad.clamp(-max_pitch_rad, max_pitch_rad);

    let head_t_pose = ik.head_t_pose_rotation.map_or_else(
        || bind_model_rotation(pose.skeleton(), ik.head),
        Quat::normalize,
    );
    let aimed_head = (yaw_then_pitch(yaw_rad, pitch_rad) * head_t_pose).normalize();
    let full_turn = (aimed_head * pose.model_rotation(ik.head).inverse()).normalize();
    let mut head_share = 1.0;
    for (joint, share) in [(ik.upper_chest, UPPER_CHEST_SHARE), (ik.neck, NECK_SHARE)] {
        if let Some(joint) = joint {
            pose.turn(joint, Quat::IDENTITY.slerp(full_turn, weight * share));
            head_share -= share;
        }
    }
    let head_turn = Quat::IDENTITY.slerp(full_turn, weight * head_share);
    pose.turn(ik.head, head_turn);

    let eye_yaw_rad = (target_yaw_rad - yaw_rad).clamp(-MAX_EYE_YAW_RAD, MAX_EYE_YAW_RAD);
    let eye_pitch_rad = (target_pitch_rad - pitch_rad).clamp(-MAX_EYE_PITCH_RAD, MAX_EYE_PITCH_RAD);
    if eye_yaw_rad.abs() > 1e-3 || eye_pitch_rad.abs() > 1e-3 {
        let eye_turn = yaw_then_pitch(eye_yaw_rad * weight, eye_pitch_rad * weight);
        for eye in ik.eyes.into_iter().flatten() {
            pose.turn(eye, eye_turn);
        }
    }
}

fn yaw_then_pitch(yaw_rad: f32, pitch_rad: f32) -> Quat {
    (Quat::from_axis_angle(Vec3::Y, yaw_rad) * Quat::from_axis_angle(Vec3::X, pitch_rad))
        .normalize()
}
