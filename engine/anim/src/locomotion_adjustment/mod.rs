//! Corrects the pose of a walking character: leans into speed changes, sinks after a landing, fits the stride to the speed
//! and holds planted feet where they stand.

mod foot_lock;
mod landing;
mod lean;
mod stride;

pub use foot_lock::{FootLock, FootLockSettings, FootPhase};
pub use landing::{CrouchSettings, LandingSettings};
pub use lean::LeanSettings;
pub use stride::StrideWarpingSettings;

use plana_core::math::{Mat3, Quat, Vec2, Vec3, WorldPosition};

use crate::pose::{PoseEdit, safe_inverse_scale, turn_joint};
use crate::two_bone_ik::{Bend, EndGoal, TwoBoneIk, solve_two_bone_ik};

const LEFT: Vec3 = Vec3::new(-1.0, 0.0, 0.0);

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Leg {
    pub thigh: u32,
    pub calf: u32,
    pub foot: u32,
    pub toes: Option<u32>,
}

/// Left comes before right.
#[derive(Clone, Copy, Debug, Default)]
pub struct LocomotionJoints {
    pub hips: Option<u32>,
    pub spine: Option<u32>,
    pub chest: Option<u32>,
    pub neck: Option<u32>,
    pub upper_arms: [Option<u32>; 2],
    pub legs: [Option<Leg>; 2],
}

#[derive(Clone, Copy, Debug)]
pub struct LocomotionFrame {
    /// Less the way the ground carried the entity, as is every world position kept in [`LocomotionAdjustmentState`]: a
    /// foot pinned to a lift rides it, and standing on it is no motion.
    pub entity_position: WorldPosition,
    pub entity_rotation: Quat,
    pub entity_scale: Vec3,
    pub delta_sec: f32,
    pub grounded: bool,
    pub crouching: bool,
    pub uses_clip_contacts: bool,
    pub clip_contacts: [bool; 2],
    pub foot_floor_m: [f32; 2],
    pub foot_ground_normal: [Vec3; 2],
    /// None where nothing looks for the ground: the feet stay where the clip holds them.
    pub foot_on_ground: [Option<FootOnGround>; 2],
}

impl Default for LocomotionFrame {
    fn default() -> Self {
        Self {
            entity_position: WorldPosition::default(),
            entity_rotation: Quat::IDENTITY,
            entity_scale: Vec3::splat(1.0),
            delta_sec: 0.0,
            grounded: true,
            crouching: false,
            uses_clip_contacts: false,
            clip_contacts: [false; 2],
            foot_floor_m: [0.0; 2],
            foot_ground_normal: [Vec3::Y; 2],
            foot_on_ground: [None; 2],
        }
    }
}

impl LocomotionFrame {
    fn time_passes(&self) -> bool {
        self.delta_sec > 0.0
    }
    pub(crate) fn world_position(&self, model_position: Vec3) -> WorldPosition {
        let offset = self.entity_rotation * (model_position * self.entity_scale);
        self.entity_position.translated(offset)
    }
    fn model_position(&self, position: WorldPosition) -> Vec3 {
        let offset = position.offset_from(self.entity_position).as_vec3();
        (self.entity_rotation.inverse() * offset) * safe_inverse_scale(self.entity_scale)
    }
}

#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct LocomotionMotion {
    pub velocity_mps: Vec3,
    pub acceleration_mps2: Vec3,
}

/// The state of the corrections that goes from tick to tick. Left comes before right.
#[derive(Clone, Debug)]
pub struct LocomotionAdjustmentState {
    pub feet: [FootLock; 2],
    pub last_entity_position: Option<WorldPosition>,
    pub last_velocity_mps: Option<Vec3>,
    pub stride_turn_rad: f32,
    pub stride_turn_velocity_per_sec: f32,
    pub lean_rad: Vec2,
    pub lean_velocity_per_sec: Vec2,
    pub climb_velocity_mps: Vec3,
    pub stride_ratio: f32,
    pub standing_sec: f32,
    pub airborne: bool,
    pub fall_speed_mps: f32,
    pub landing_drop_m: f32,
    pub landing_drop_velocity_mps: f32,
    pub foot_ground: Option<[FootGround; 2]>,
    pub pelvis_offset_m: f32,
    pub pelvis_offset_velocity_mps: f32,
    pub pelvis_reach_m: f32,
    pub crouch: f32,
    pub crouch_velocity_per_sec: f32,
    pub pinned_hips_drop_m: f32,
    pub pinned_hips_drop_velocity_mps: f32,
    pub pinned_hips_goal_m: f32,
}

impl Default for LocomotionAdjustmentState {
    fn default() -> Self {
        Self {
            feet: Default::default(),
            last_entity_position: None,
            last_velocity_mps: None,
            stride_turn_rad: 0.0,
            stride_turn_velocity_per_sec: 0.0,
            lean_rad: Vec2::ZERO,
            lean_velocity_per_sec: Vec2::ZERO,
            climb_velocity_mps: Vec3::ZERO,
            stride_ratio: 1.0,
            standing_sec: 0.0,
            airborne: false,
            fall_speed_mps: 0.0,
            landing_drop_m: 0.0,
            landing_drop_velocity_mps: 0.0,
            foot_ground: None,
            pelvis_offset_m: 0.0,
            pelvis_offset_velocity_mps: 0.0,
            pelvis_reach_m: 0.0,
            crouch: 0.0,
            crouch_velocity_per_sec: 0.0,
            pinned_hips_drop_m: 0.0,
            pinned_hips_drop_velocity_mps: 0.0,
            pinned_hips_goal_m: 0.0,
        }
    }
}

/// Where a foot belongs on the ground under it, also when the leg is too short to put it there flat.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct FootOnGround {
    pub ankle: Vec3,
    pub rotation: Quat,
}

/// The ground under one foot, against the origin of the character.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct FootGround {
    pub height_m: f32,
    pub probed: WorldPosition,
    pub velocity_mps: f32,
}

fn solve_leg(leg: &Leg, target: Vec3, foot_rotation: Quat, pose: &mut PoseEdit) {
    let ik = TwoBoneIk {
        root: leg.thigh,
        mid: leg.calf,
        end: leg.foot,
        target,
        bend: Bend::AsPosed,
        end_goal: EndGoal::Rotation(foot_rotation),
        weight: 1.0,
    };
    solve_two_bone_ik(&ik, pose);
}

/// Moves the ankle and leaves the foot turned as it is.
fn move_ankle(leg: &Leg, target: Vec3, pose: &mut PoseEdit) {
    solve_leg(leg, target, pose.model_rotation(leg.foot), pose);
}

#[derive(Clone, Copy, Default)]
struct HipsMove {
    offset: Vec3,
    spine_bend_rad: f32,
    head_up_rad: f32,
    arm_hang_ratio: f32,
}

fn move_hips_over_feet(hips_move: &HipsMove, joints: &LocomotionJoints, pose: &mut PoseEdit) {
    let (Some(hips), [Some(left), Some(right)]) = (joints.hips, joints.legs) else {
        return;
    };
    let legs = [left, right].map(|leg| (leg, pose.model_position(leg.foot)));
    let local_offset = match pose.parent(hips) {
        Some(parent) => Mat3::from_mat4(*pose.model_matrix(parent)).inverse() * hips_move.offset,
        None => hips_move.offset,
    };
    let bend_rad = hips_move.spine_bend_rad;
    let arms_rad = -bend_rad * hips_move.arm_hang_ratio;
    pose.edit_local_poses(|skeleton, local_poses| {
        local_poses[hips as usize].translation += local_offset;
        let turns = [
            (joints.spine, bend_rad),
            (joints.upper_arms[0], arms_rad),
            (joints.upper_arms[1], arms_rad),
            (joints.neck, -hips_move.head_up_rad),
        ];
        for (joint, angle_rad) in turns {
            if let Some(joint) = joint {
                turn_joint(
                    skeleton,
                    local_poses,
                    joint,
                    Quat::from_axis_angle(LEFT, angle_rad),
                );
            }
        }
    });
    for (leg, ankle) in legs {
        move_ankle(&leg, ankle, pose);
    }
}

impl LocomotionAdjustmentState {
    pub fn track_motion(&mut self, frame: &LocomotionFrame) -> LocomotionMotion {
        if !frame.time_passes() {
            return LocomotionMotion {
                velocity_mps: self.last_velocity_mps.unwrap_or_default(),
                acceleration_mps2: Vec3::ZERO,
            };
        }
        let Some(last_position) = self.last_entity_position.replace(frame.entity_position) else {
            return LocomotionMotion::default();
        };
        let moved = frame.entity_position.offset_from(last_position).as_vec3();
        let velocity_mps = moved / frame.delta_sec;
        let last_velocity_mps = self.last_velocity_mps.replace(velocity_mps);
        LocomotionMotion {
            velocity_mps,
            acceleration_mps2: last_velocity_mps
                .map_or(Vec3::ZERO, |last| (velocity_mps - last) / frame.delta_sec),
        }
    }
}

fn leg_length_m(leg: &Leg, pose: &PoseEdit) -> f32 {
    let [thigh, calf, foot] =
        [leg.thigh, leg.calf, leg.foot].map(|joint| pose.model_position(joint));
    (thigh - calf).length() + (calf - foot).length()
}

/// Zero for a foot without toes.
pub(crate) fn ankle_to_ball(leg: &Leg, foot_rotation: Quat, pose: &PoseEdit) -> Vec3 {
    leg.toes.map_or(Vec3::ZERO, |toes| {
        let posed = pose.model_position(toes) - pose.model_position(leg.foot);
        foot_rotation * pose.model_rotation(leg.foot).inverse() * posed
    })
}

/// A leg that swings to a place out of its reach straightens gently instead of all at once.
fn soft_reach_m(wanted_m: f32, posed_m: f32, reach_m: f32) -> f32 {
    const EASED_RATIO: f32 = 0.9;
    let eased_from_m = (reach_m * EASED_RATIO).max(posed_m);
    let eased_m = reach_m - eased_from_m;
    if wanted_m <= eased_from_m || eased_m < 1e-4 {
        return wanted_m.min(reach_m);
    }
    eased_from_m + eased_m * (1.0 - ((eased_from_m - wanted_m) / eased_m).exp())
}
