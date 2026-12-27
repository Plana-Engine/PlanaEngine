//! Swings each arm at the shoulder until the forearm and the hand leave the body. A clip made for a character with other
//! proportions puts them inside it.

use plana_asset::humanoid::{Avatar, BoneId};
use plana_core::math::{FloatExt, Quat, Vec3, normalize_or_identity};

use crate::pose::{JointCapsule, JointTransform};

/// The push starts this far from a body shape and grows smoothly, so an arm that swings past it does not jerk.
const SOFT_CONTACT_M: f32 = 0.04;
const MAX_SWING_RAD: f32 = 0.45;
const SOLVE_ITERATIONS: u32 = 4;
/// Keeps a hand that swings past the middle of the body on its own side.
const OWN_SIDE_BIAS_M: f32 = 0.15;
/// How far a flat end bulges, as a share of its radius.
const FLAT_END_BULGE_RATIO: f32 = 0.35;

#[derive(Clone, Debug)]
pub struct ArmClearanceRig {
    hips: u32,
    body: Vec<JointCapsule>,
    arms: [Arm; 2],
}

#[derive(Clone, Debug)]
struct Arm {
    shoulder: u32,
    spheres: Vec<JointSphere>,
}

#[derive(Clone, Copy, Debug)]
struct JointSphere {
    joint: u32,
    center_m: Vec3,
    radius_m: f32,
}

impl ArmClearanceRig {
    /// `None` for an avatar without hips, arms or body shapes.
    pub fn new(avatar: &Avatar) -> Option<Self> {
        let arm = |shoulder| {
            Some(Arm {
                shoulder: avatar.joint_index(shoulder)?,
                spheres: Vec::new(),
            })
        };
        let mut rig = Self {
            hips: avatar.joint_index(BoneId::Hips)?,
            body: Vec::new(),
            arms: [arm(BoneId::LeftUpperArm)?, arm(BoneId::RightUpperArm)?],
        };
        for shape in &avatar.body_shapes {
            let Some(joint) = avatar.joint_index(shape.bone) else {
                continue;
            };
            let (side, is_hand) = match shape.bone {
                BoneId::LeftLowerArm => (0, false),
                BoneId::LeftHand => (0, true),
                BoneId::RightLowerArm => (1, false),
                BoneId::RightHand => (1, true),
                _ => {
                    rig.body.push(JointCapsule {
                        joint,
                        start_m: shape.start_m,
                        end_m: shape.end_m,
                        start_radius_m: shape.start_radius_m,
                        end_radius_m: shape.end_radius_m,
                        flat_ends: shape.flat_ends,
                    });
                    continue;
                }
            };
            let sphere = |center_m, radius_m| JointSphere {
                joint,
                center_m,
                radius_m,
            };
            let middle_m = (shape.start_m + shape.end_m) * 0.5;
            let spheres = &mut rig.arms[side].spheres;
            if is_hand {
                let middle_radius_m = f32::midpoint(shape.start_radius_m, shape.end_radius_m);
                spheres.push(sphere(middle_m, middle_radius_m));
                spheres.push(sphere(shape.start_m, shape.start_radius_m));
                spheres.push(sphere(shape.end_m, shape.end_radius_m));
            } else {
                // A sleeve gives way to the clothes it rests on, so only the middle of a forearm stays outside the body.
                spheres.push(sphere(middle_m, 0.0));
            }
        }
        (!rig.body.is_empty()).then_some(rig)
    }

    /// `model_poses` is the pose in the space of the model. `body` only lends its memory.
    pub fn keep_arms_out_of_body(
        &self,
        model_poses: &[JointTransform],
        body: &mut Vec<JointCapsule>,
        local_poses: &mut [JointTransform],
    ) {
        let to_model = |joint: u32, local_m: Vec3| {
            let pose = &model_poses[joint as usize];
            pose.translation + pose.rotation * (pose.scale * local_m)
        };
        body.clear();
        body.extend(self.body.iter().map(|capsule| JointCapsule {
            start_m: to_model(capsule.joint, capsule.start_m),
            end_m: to_model(capsule.joint, capsule.end_m),
            ..*capsule
        }));

        // Every push leads away from the line through the middle of the body. Its direction does not depend on the shape
        // the arm is in, so it cannot flip from one frame to the next.
        let position_m = |joint: u32| model_poses[joint as usize].translation;
        let hips_m = position_m(self.hips);
        let shoulders_m = [0, 1].map(|side: usize| position_m(self.arms[side].shoulder));
        let up = ((shoulders_m[0] + shoulders_m[1]) * 0.5 - hips_m).normalize();
        for (side, arm) in self.arms.iter().enumerate() {
            let shoulder_m = shoulders_m[side];
            let to_own_side = (shoulder_m - shoulders_m[1 - side]).normalize();
            let mut swing = Quat::IDENTITY;
            for iteration in 0..SOLVE_ITERATIONS {
                // Soft pushes in every round would add up to a wide gap.
                let softness_m = if iteration == 0 { SOFT_CONTACT_M } else { 0.0 };
                let mut moved = false;
                for sphere in &arm.spheres {
                    let reach_m = swing * (to_model(sphere.joint, sphere.center_m) - shoulder_m);
                    let center_m = shoulder_m + reach_m;
                    let from_hips_m = center_m - hips_m;
                    let direction = (from_hips_m - up * from_hips_m.dot(up)
                        + to_own_side * OWN_SIDE_BIAS_M)
                        .normalize();
                    let push_m = push_out_m(body, center_m, sphere.radius_m, softness_m, direction);
                    if push_m < 1e-4 || reach_m.dot(reach_m) < 1e-6 {
                        continue;
                    }
                    let turn = turn_between(reach_m, reach_m + direction * push_m);
                    swing = (turn * swing).normalize();
                    moved = true;
                }
                if !moved {
                    break;
                }
            }
            if swing.w.abs() >= 1.0 - 1e-7 {
                continue;
            }
            let model_rotation = model_poses[arm.shoulder as usize].rotation;
            let local_rotation = &mut local_poses[arm.shoulder as usize].rotation;
            let turn = model_rotation.inverse() * limit_swing(swing) * model_rotation;
            *local_rotation = (*local_rotation * turn).normalize();
        }
    }
}

fn depth_m(capsule: &JointCapsule, point_m: Vec3) -> f32 {
    let along_m = capsule.end_m - capsule.start_m;
    let length_squared = along_m.dot(along_m);
    let line_share = if length_squared > 1e-8 {
        (point_m - capsule.start_m).dot(along_m) / length_squared
    } else {
        0.0
    };
    let share = line_share.clamp(0.0, 1.0);
    let from_line = point_m - capsule.start_m - along_m * line_share;
    let bulge = if capsule.flat_ends {
        1.0 / FLAT_END_BULGE_RATIO
    } else {
        1.0
    };
    let past_end = along_m * ((line_share - share) * bulge);
    capsule.start_radius_m.lerp(capsule.end_radius_m, share) - (from_line + past_end).length()
}

/// How far a sphere has to move along a direction to leave the body.
fn push_out_m(
    body: &[JointCapsule],
    center_m: Vec3,
    radius_m: f32,
    softness_m: f32,
    direction: Vec3,
) -> f32 {
    let mut moved_m = 0.0;
    for _ in 0..SOLVE_ITERATIONS {
        let moved_center_m = center_m + direction * moved_m;
        let depths_m = body
            .iter()
            .map(|capsule| depth_m(capsule, moved_center_m) + radius_m + softness_m);
        moved_m += depths_m.fold(0.0, f32::max);
    }
    if moved_m < 2.0 * softness_m {
        moved_m * moved_m / (4.0 * softness_m)
    } else {
        moved_m - softness_m
    }
}

fn turn_between(from: Vec3, to: Vec3) -> Quat {
    let lengths = (from.dot(from) * to.dot(to)).sqrt();
    let axis = from.cross(to);
    normalize_or_identity(Quat::from_xyzw(
        axis.x,
        axis.y,
        axis.z,
        lengths + from.dot(to),
    ))
}

fn limit_swing(swing: Quat) -> Quat {
    const FREE_RAD: f32 = MAX_SWING_RAD * 0.5;
    const SOFT_RAD: f32 = MAX_SWING_RAD - FREE_RAD;
    let axis = Vec3::new(swing.x, swing.y, swing.z);
    let sin_half = axis.length();
    let angle_rad = 2.0 * sin_half.atan2(swing.w);
    if angle_rad <= FREE_RAD {
        return swing;
    }
    let limited_rad = FREE_RAD + SOFT_RAD * ((angle_rad - FREE_RAD) / SOFT_RAD).tanh();
    Quat::from_axis_angle(axis / sin_half, limited_rad)
}
