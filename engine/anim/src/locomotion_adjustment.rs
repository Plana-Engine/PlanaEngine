//! Corrects the pose of a walking character: leans into speed changes, sinks after a landing, fits the stride to the speed
//! and holds planted feet where they stand.

use std::f32::consts::{E, LN_2};

use plana_asset::skeleton::Skeleton;
use plana_core::math::{Mat3, Quat, Vec2, Vec3, WorldPosition, mix, slerp_shortest, smoothstep};

use crate::inertialization::{damp_spring, decay_spring};
use crate::pose::{
    JointTransform, PoseEdit, bind_model_rotation, parent_model_rotation, safe_inverse_scale,
    turn_joint,
};
use crate::two_bone_ik::{Bend, EndGoal, TwoBoneIk, solve_two_bone_ik};

const LEFT: Vec3 = Vec3::new(-1.0, 0.0, 0.0);

#[derive(Clone, Copy, Debug)]
pub struct FootLockSettings {
    pub ball_contact_height_m: f32,
    pub ankle_contact_height_m: f32,
    pub contact_speed_mps: f32,
    pub unlock_distance_m: f32,
    pub release_half_life_sec: f32,
    pub swing_clearance_m: f32,
    pub settle_step_distance_m: f32,

    pub locked_speed_ratio: f32,
    pub clip_contact_reach_ratio: f32,

    pub full_swing_speed_ratio: f32,
    pub lift_half_life_sec: f32,
    pub out_of_floor_half_life_sec: f32,
    pub lift_lookahead_sec: f32,

    pub standing_speed_mps: f32,
    pub settle_delay_sec: f32,
    pub settle_base_sec: f32,
    pub settle_sec_per_m: f32,
    pub settle_lift_fraction: f32,
    pub settle_travel_start_fraction: f32,

    pub flatten_half_life_sec: f32,
    pub pinned_reach_ratio: f32,
    pub pinned_hips_half_life_sec: f32,
    pub pin_stop_half_life_sec: f32,

    pub min_stance_sec: f32,
    pub pose_jump_hold_sec: f32,
    pub pose_jump_hold_reach_m: f32,
}

impl Default for FootLockSettings {
    fn default() -> Self {
        Self {
            ball_contact_height_m: 0.05,
            ankle_contact_height_m: 0.13,
            contact_speed_mps: 0.9,
            unlock_distance_m: 0.16,
            release_half_life_sec: 0.06,
            swing_clearance_m: 0.06,
            settle_step_distance_m: 0.12,
            locked_speed_ratio: 1.5,
            clip_contact_reach_ratio: 2.5,
            full_swing_speed_ratio: 1.4,
            lift_half_life_sec: 0.025,
            out_of_floor_half_life_sec: 0.008,
            lift_lookahead_sec: 0.05,
            standing_speed_mps: 0.1,
            settle_delay_sec: 0.1,
            settle_base_sec: 0.24,
            settle_sec_per_m: 0.6,
            settle_lift_fraction: 0.35,
            settle_travel_start_fraction: 0.25,
            flatten_half_life_sec: 0.06,
            pinned_reach_ratio: 0.985,
            pinned_hips_half_life_sec: 0.05,
            pin_stop_half_life_sec: 0.025,
            min_stance_sec: 0.1,
            pose_jump_hold_sec: 0.1,
            pose_jump_hold_reach_m: 0.08,
        }
    }
}

#[derive(Clone, Copy, Debug)]
pub struct LeanSettings {
    pub lean_deg_per_mps2: f32,
    pub max_lean_deg: f32,
    pub lean_half_life_sec: f32,
    pub uphill_fraction: f32,
    pub uphill_half_life_sec: f32,
    pub max_uphill_deg: f32,
    pub uphill_full_speed_mps: f32,
    pub spine_fraction: f32,
    pub body_fraction: f32,
}

impl Default for LeanSettings {
    fn default() -> Self {
        Self {
            lean_deg_per_mps2: 1.6,
            max_lean_deg: 9.0,
            lean_half_life_sec: 0.12,
            uphill_fraction: 0.35,
            uphill_half_life_sec: 0.15,
            max_uphill_deg: 40.0,
            uphill_full_speed_mps: 1.0,
            spine_fraction: 0.6,
            body_fraction: 0.5,
        }
    }
}

#[derive(Clone, Copy, Debug)]
pub struct StrideWarpingSettings {
    pub min_stride_ratio: f32,
    pub max_stride_ratio: f32,
    pub min_speed_mps: f32,
    pub half_life_sec: f32,
}

impl Default for StrideWarpingSettings {
    fn default() -> Self {
        Self {
            min_stride_ratio: 0.7,
            max_stride_ratio: 1.5,
            min_speed_mps: 0.3,
            half_life_sec: 0.06,
        }
    }
}

#[derive(Clone, Copy, Debug)]
pub struct LandingSettings {
    pub fall_speed_fraction: f32,
    pub running_speed_mps: f32,
    pub running_scale: f32,
    pub hard_landing_speed_mps: f32,
    pub max_drop_m: f32,
    pub recover_half_life_sec: f32,
    pub spine_bend_deg_per_m: f32,
}

impl Default for LandingSettings {
    fn default() -> Self {
        Self {
            fall_speed_fraction: 1.0,
            running_speed_mps: 4.0,
            running_scale: 0.7,
            hard_landing_speed_mps: 9.0,
            max_drop_m: 0.32,
            recover_half_life_sec: 0.09,
            spine_bend_deg_per_m: 70.0,
        }
    }
}

#[derive(Clone, Copy, Debug)]
pub struct CrouchSettings {
    pub hips_drop_m: f32,
    pub hips_back_m: f32,
    pub spine_bend_deg: f32,
    pub head_up_fraction: f32,
    pub arm_hang_ratio: f32,
    pub half_life_sec: f32,
}

impl Default for CrouchSettings {
    fn default() -> Self {
        Self {
            hips_drop_m: 0.24,
            hips_back_m: 0.08,
            spine_bend_deg: 32.0,
            head_up_fraction: 0.75,
            arm_hang_ratio: 1.3,
            half_life_sec: 0.07,
        }
    }
}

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

/// What the clips of this tick say about the gait.
#[derive(Clone, Copy, Debug, Default)]
pub struct LocomotionPoseOutput {
    pub clip_speed_mps: f32,
    pub clip_direction: Vec2,
    pub uses_clip_contacts: bool,
    pub clip_contacts: [bool; 2],
    pub pose_jump_count: u32,
    pub plays_recorded_gait: bool,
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
    pub pose_jump_count: u32,
    pub plays_recorded_gait: bool,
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
            pose_jump_count: 0,
            plays_recorded_gait: false,
        }
    }
}

impl LocomotionFrame {
    fn time_passes(&self) -> bool {
        self.delta_sec > 0.0
    }
    fn world_position(&self, model_position: Vec3) -> WorldPosition {
        let offset = self.entity_rotation * (model_position * self.entity_scale);
        self.entity_position.translated(offset)
    }
    fn model_position(&self, position: WorldPosition) -> Vec3 {
        let offset = position.offset_from(self.entity_position).to_f32();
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

/// The ground under one foot, against the origin of the character.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct FootGround {
    pub height_m: f32,
    pub probed_m: f32,
    pub velocity_mps: f32,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum FootPhase {
    #[default]
    Free,
    /// Held at its lock position.
    Locked,
    /// On the step that closes a wide stance.
    Settling,
}

#[derive(Clone, Copy, Debug, Default)]
pub struct FootLock {
    pub phase: FootPhase,
    pub lock_position: WorldPosition,
    pub release_offset_m: Vec3,
    pub lift_m: f32,
    locked_sec: f32,
    lock_pose_jump_count: u32,
    pose_jump_hold_sec: f32,
    pose_jump_hold_reach_m: f32,
    lock_floor_y: f64,
    lock_height_m: f32,
    pin_velocity_mps: Vec3,
    release_velocity_mps: Vec3,
    lift_velocity_mps: f32,
    settle_duration_sec: f32,
    settle_height_m: f32,
    settle_progress: f32,
    flatten_weight: f32,
    previous: Option<PreviousFoot>,
}

#[derive(Clone, Copy, Debug)]
struct PreviousFoot {
    shown: WorldPosition,
    shown_velocity_mps: Vec3,
    animated: WorldPosition,
    height_m: f32,
}

impl FootLock {
    pub fn is_locked(&self) -> bool {
        self.phase == FootPhase::Locked
    }
}

fn smooth_ramp(x: f32) -> f32 {
    let p = x.clamp(0.0, 1.0);
    p * p * p * (p * (p * 6.0 - 15.0) + 10.0)
}
fn smooth_ramp_rate(x: f32) -> f32 {
    let p = x.clamp(0.0, 1.0);
    30.0 * p * p * (p - 1.0) * (p - 1.0)
}

fn settle_height(progress: f32, lift_fraction: f32) -> f32 {
    smooth_ramp(progress / lift_fraction).min(smooth_ramp((1.0 - progress) / lift_fraction))
}
fn settle_height_rate(progress: f32, lift_fraction: f32) -> f32 {
    if progress < 0.5 {
        smooth_ramp_rate(progress / lift_fraction) / lift_fraction
    } else {
        -smooth_ramp_rate((1.0 - progress) / lift_fraction) / lift_fraction
    }
}

/// The share of an old value that is left after some time.
fn share_left(delta_sec: f32, half_life_sec: f32) -> f32 {
    (-delta_sec / half_life_sec).exp2()
}

fn level_offset(to: WorldPosition, from: WorldPosition) -> Vec3 {
    let offset = to.offset_from(from).to_f32();
    Vec3::new(offset.x, 0.0, offset.z)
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
        Some(parent) => Mat3::from_mat4(pose.model_matrix(parent)).inverse() * hips_move.offset,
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
                    Quat::angle_axis(angle_rad, LEFT),
                );
            }
        }
    });
    for (leg, ankle) in legs {
        move_ankle(&leg, ankle, pose);
    }
}

/// Moves the hips on a circle about the floor below them.
fn tilt_body_about_floor(
    skeleton: &Skeleton,
    local_poses: &mut [JointTransform],
    hips: u32,
    tilt: Quat,
) {
    let mut hips_position = local_poses[hips as usize].translation;
    let mut next = skeleton.joints[hips as usize].parent;
    while let Some(parent) = next {
        let local = &local_poses[parent as usize];
        hips_position = local.translation + local.rotation * hips_position;
        next = skeleton.joints[parent as usize].parent;
    }
    let pivot = Vec3::new(hips_position.x, 0.0, hips_position.z);
    let moved = pivot + tilt * (hips_position - pivot);
    let to_parent = parent_model_rotation(skeleton, local_poses, hips).inverse();
    local_poses[hips as usize].translation += to_parent * (moved - hips_position);
    turn_joint(skeleton, local_poses, hips, tilt);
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
        let moved = frame.entity_position.offset_from(last_position).to_f32();
        let velocity_mps = moved / frame.delta_sec;
        let last_velocity_mps = self.last_velocity_mps.replace(velocity_mps);
        LocomotionMotion {
            velocity_mps,
            acceleration_mps2: last_velocity_mps
                .map_or(Vec3::ZERO, |last| (velocity_mps - last) / frame.delta_sec),
        }
    }

    /// Runs before the model matrices of the pose exist.
    pub fn lean(
        &mut self,
        settings: &LeanSettings,
        frame: &LocomotionFrame,
        motion: &LocomotionMotion,
        joints: &LocomotionJoints,
        skeleton: &Skeleton,
        local_poses: &mut [JointTransform],
    ) {
        let Some(spine) = joints.spine else {
            return;
        };
        if frame.time_passes() {
            let leans = frame.grounded && !frame.uses_clip_contacts && !frame.plays_recorded_gait;
            let motion = if leans {
                *motion
            } else {
                LocomotionMotion::default()
            };
            let uphill_rad = self.uphill_lean_rad(settings, frame, motion.velocity_mps);
            let local = frame.entity_rotation.inverse() * motion.acceleration_mps2;
            let max_rad = settings.max_lean_deg.to_radians();
            let lean_rad = |acceleration_mps2: f32| {
                (acceleration_mps2 * settings.lean_deg_per_mps2.to_radians())
                    .clamp(-max_rad, max_rad)
            };
            let goal_rad = Vec2::new(
                lean_rad(local.dot(Vec3::RIGHT)),
                lean_rad(local.dot(Vec3::FORWARD)),
            );
            damp_spring(
                &mut self.lean_rad,
                &mut self.lean_velocity_per_sec,
                goal_rad + uphill_rad,
                settings.lean_half_life_sec,
                frame.delta_sec,
            );
        }
        let Vec2 {
            x: right_rad,
            y: forward_rad,
        } = self.lean_rad;
        if right_rad.abs() < 1e-5 && forward_rad.abs() < 1e-5 {
            return;
        }
        let mut upper_body_rad = right_rad;
        if let Some(hips) = joints.hips.filter(|_| settings.body_fraction > 0.0) {
            let body_rad = right_rad * settings.body_fraction.min(1.0);
            let tilt = Quat::angle_axis(body_rad, Vec3::FORWARD);
            tilt_body_about_floor(skeleton, local_poses, hips, tilt);
            upper_body_rad -= body_rad;
        }
        let lean =
            Quat::angle_axis(upper_body_rad, Vec3::FORWARD) * Quat::angle_axis(forward_rad, LEFT);
        let chest = joints.chest.filter(|&chest| chest != spine);
        let spine_share = if chest.is_some() {
            settings.spine_fraction
        } else {
            1.0
        };
        for (joint, share) in [(Some(spine), spine_share), (chest, 1.0 - spine_share)] {
            if let Some(joint) = joint {
                let turn = slerp_shortest(Quat::IDENTITY, lean, share);
                turn_joint(skeleton, local_poses, joint, turn);
            }
        }
    }

    fn uphill_lean_rad(
        &mut self,
        settings: &LeanSettings,
        frame: &LocomotionFrame,
        velocity_mps: Vec3,
    ) -> Vec2 {
        let left = share_left(frame.delta_sec, settings.uphill_half_life_sec);
        self.climb_velocity_mps = mix(velocity_mps, self.climb_velocity_mps, left);
        let local = frame.entity_rotation.inverse() * self.climb_velocity_mps;
        let speed_mps = local.x.hypot(local.z);
        if local.y <= 0.0 || speed_mps <= 1e-3 {
            return Vec2::ZERO;
        }
        let slope_rad = local
            .y
            .atan2(speed_mps)
            .min(settings.max_uphill_deg.to_radians());
        let speed_share = (speed_mps / settings.uphill_full_speed_mps).min(1.0);
        let lean_rad = slope_rad * settings.uphill_fraction * speed_share;
        Vec2::new(local.dot(Vec3::RIGHT), local.dot(Vec3::FORWARD)) * (lean_rad / speed_mps)
    }

    /// Sinks the hips after a fall, with the feet where they are.
    pub fn absorb_landing(
        &mut self,
        settings: &LandingSettings,
        frame: &LocomotionFrame,
        velocity_mps: Vec3,
        joints: &LocomotionJoints,
        pose: &mut PoseEdit,
    ) {
        if frame.time_passes() {
            if frame.grounded {
                if self.fall_speed_mps > 0.0 {
                    self.landing_drop_velocity_mps =
                        -landing_kick_mps(settings, self.fall_speed_mps, velocity_mps);
                    self.fall_speed_mps = 0.0;
                }
                decay_spring(
                    &mut self.landing_drop_m,
                    &mut self.landing_drop_velocity_mps,
                    settings.recover_half_life_sec,
                    frame.delta_sec,
                );
            } else {
                self.fall_speed_mps = (-velocity_mps.y).max(0.0);
                self.landing_drop_m = 0.0;
                self.landing_drop_velocity_mps = 0.0;
            }
        }
        if self.landing_drop_m.abs() < 1e-4 {
            return;
        }
        let offset = Vec3::UP * self.landing_drop_m * safe_inverse_scale(frame.entity_scale);
        let hips_move = HipsMove {
            offset,
            spine_bend_rad: settings.spine_bend_deg_per_m.to_radians() * -self.landing_drop_m,
            ..HipsMove::default()
        };
        move_hips_over_feet(&hips_move, joints, pose);
    }

    pub fn crouch(
        &mut self,
        settings: &CrouchSettings,
        frame: &LocomotionFrame,
        joints: &LocomotionJoints,
        pose: &mut PoseEdit,
    ) {
        if frame.time_passes() {
            let goal = f32::from(frame.crouching && frame.grounded);
            damp_spring(
                &mut self.crouch,
                &mut self.crouch_velocity_per_sec,
                goal,
                settings.half_life_sec,
                frame.delta_sec,
            );
        }
        if self.crouch < 1e-3 {
            return;
        }
        let bend_rad = settings.spine_bend_deg.to_radians() * self.crouch;
        let ground_drop_m = (-self.pelvis_offset_m * frame.entity_scale.y.abs()).max(0.0);
        let hips_drop_m = (settings.hips_drop_m - ground_drop_m).max(0.0);
        let offset = Vec3::UP * -hips_drop_m - Vec3::FORWARD * settings.hips_back_m;
        let hips_move = HipsMove {
            offset: offset * self.crouch * safe_inverse_scale(frame.entity_scale),
            spine_bend_rad: bend_rad,
            head_up_rad: bend_rad * settings.head_up_fraction,
            arm_hang_ratio: settings.arm_hang_ratio,
        };
        move_hips_over_feet(&hips_move, joints, pose);
    }

    /// Lengthens the steps of a clip that is slower than the character, and turns them along its way.
    pub fn warp_stride(
        &mut self,
        settings: &StrideWarpingSettings,
        frame: &LocomotionFrame,
        velocity_mps: Vec3,
        clip_velocity_mps: Vec2,
        joints: &LocomotionJoints,
        pose: &mut PoseEdit,
    ) {
        let clip_speed_mps = clip_velocity_mps.length();
        let Some(hips) = joints
            .hips
            .filter(|_| frame.grounded && clip_speed_mps > 0.1)
        else {
            self.stride_ratio = 1.0;
            return;
        };
        let local = (frame.entity_rotation.inverse() * velocity_mps)
            * safe_inverse_scale(frame.entity_scale);
        let speed_mps = local.x.hypot(local.z);
        let clip_direction =
            Vec3::new(clip_velocity_mps.x, 0.0, clip_velocity_mps.y) / clip_speed_mps;
        let (mut direction, mut goal_ratio) = (clip_direction, 1.0);
        if !frame.plays_recorded_gait && speed_mps >= settings.min_speed_mps && speed_mps > 0.0 {
            goal_ratio = (speed_mps / clip_speed_mps)
                .clamp(settings.min_stride_ratio, settings.max_stride_ratio);
            direction = Vec3::new(local.x, 0.0, local.z) / speed_mps;
        }
        let left = share_left(frame.delta_sec.max(0.0), settings.half_life_sec);
        self.stride_ratio = mix(goal_ratio, self.stride_ratio, left);
        let ratio = self.stride_ratio;
        if (ratio - 1.0).abs() < 0.01 && direction.dot(clip_direction) > 0.9999 {
            return;
        }
        let hips_position = pose.model_position(hips);
        for leg in joints.legs.iter().flatten() {
            let foot = pose.model_position(leg.foot);
            let along_m = (foot - hips_position).dot(clip_direction);
            let target = foot + (direction * ratio - clip_direction) * along_m;
            move_ankle(leg, target, pose);
        }
    }

    /// Holds planted feet where they stand and keeps swinging ones off the floor.
    pub fn lock_feet(
        &mut self,
        settings: &FootLockSettings,
        frame: &LocomotionFrame,
        joints: &LocomotionJoints,
        pose: &mut PoseEdit,
    ) {
        let body_standing = frame.grounded
            && !frame.uses_clip_contacts
            && self
                .last_velocity_mps
                .is_some_and(|velocity| velocity.length() < settings.standing_speed_mps);
        if frame.time_passes() {
            self.start_settling_step(settings, frame, body_standing);
            damp_spring(
                &mut self.pinned_hips_drop_m,
                &mut self.pinned_hips_drop_velocity_mps,
                self.pinned_hips_goal_m,
                settings.pinned_hips_half_life_sec,
                frame.delta_sec,
            );
            self.pinned_hips_drop_m = self.pinned_hips_drop_m.max(0.0);
        }
        if self.pinned_hips_drop_m > 1e-4 {
            let hips_move = HipsMove {
                offset: Vec3::UP * -self.pinned_hips_drop_m,
                ..HipsMove::default()
            };
            move_hips_over_feet(&hips_move, joints, pose);
        }
        let mut needed_drop_m = f32::NEG_INFINITY;
        for (side, leg) in joints.legs.iter().enumerate() {
            let Some(leg) = leg else {
                continue;
            };
            let other_foot_planted = self.feet[1 - side].is_locked();
            let foot = &mut self.feet[side];
            let ankle = pose.model_position(leg.foot);
            let raised_thigh = pose.model_position(leg.thigh) + Vec3::UP * self.pinned_hips_drop_m;
            let animated = AnimatedFoot {
                stands_in_clip: frame.clip_contacts[side],
                body_standing,
                other_foot_planted,
                leg_reach_m: (raised_thigh - ankle).length(),
                ..AnimatedFoot::measure(leg, frame, frame.foot_floor_m[side], foot, pose)
            };
            let mut step = FootStep {
                settings,
                frame,
                animated,
                foot,
            };
            if frame.time_passes() {
                step.advance();
            }
            if let Some(drop_m) = step.place(leg, pose) {
                needed_drop_m = needed_drop_m.max(self.pinned_hips_drop_m + drop_m);
            }
        }
        if frame.time_passes() {
            self.pinned_hips_goal_m = needed_drop_m.max(0.0);
        }
    }

    /// A body that has stood for a moment with a foot far from its place in the clip takes a step to it.
    fn start_settling_step(
        &mut self,
        settings: &FootLockSettings,
        frame: &LocomotionFrame,
        body_standing: bool,
    ) {
        if !body_standing {
            self.standing_sec = 0.0;
            for foot in &mut self.feet {
                if foot.phase == FootPhase::Settling {
                    foot.phase = FootPhase::Free;
                }
            }
            return;
        }
        self.standing_sec += frame.delta_sec;
        if self.standing_sec < settings.settle_delay_sec
            || !self.feet.iter().all(FootLock::is_locked)
            || settings.settle_step_distance_m <= 0.0
        {
            return;
        }
        let offsets_m = self.feet.map(|foot| {
            foot.previous.map_or(Vec3::ZERO, |previous| {
                level_offset(foot.lock_position, previous.animated)
            })
        });
        let side = usize::from(offsets_m[0].length() < offsets_m[1].length());
        if offsets_m[side].length() <= settings.settle_step_distance_m {
            return;
        }
        let foot = &mut self.feet[side];
        foot.phase = FootPhase::Settling;
        foot.release_offset_m = offsets_m[side];
        foot.release_velocity_mps = Vec3::ZERO;
        foot.settle_progress = 0.0;
    }
}

/// How fast the hips drop after a landing.
fn landing_kick_mps(settings: &LandingSettings, fall_speed_mps: f32, velocity_mps: Vec3) -> f32 {
    let damping_per_sec = 2.0 * LN_2 / settings.recover_half_life_sec;
    let max_kick_mps = settings.max_drop_m * E * damping_per_sec;
    let level_speed_mps = velocity_mps.x.hypot(velocity_mps.z);
    let running = (level_speed_mps / settings.running_speed_mps).clamp(0.0, 1.0);
    let hard = (2.0 * fall_speed_mps / settings.hard_landing_speed_mps - 1.0).clamp(0.0, 1.0);
    let kick_mps = (fall_speed_mps * settings.fall_speed_fraction).min(max_kick_mps);
    kick_mps * mix(1.0, settings.running_scale, running * (1.0 - hard))
}

/// Where the clip puts a foot this tick.
#[derive(Clone, Copy)]
struct AnimatedFoot {
    stands_in_clip: bool,
    body_standing: bool,
    other_foot_planted: bool,
    has_ball: bool,
    leg_reach_m: f32,
    ankle: Vec3,
    /// The ball of the foot, or the ankle of a foot without toes.
    support: Vec3,
    position: WorldPosition,
    floor_y: f64,
    height_m: f32,
    speed_mps: f32,
}

impl AnimatedFoot {
    fn measure(
        leg: &Leg,
        frame: &LocomotionFrame,
        floor_m: f32,
        foot: &FootLock,
        pose: &PoseEdit,
    ) -> Self {
        let ankle = pose.model_position(leg.foot);
        let support = leg.toes.map_or(ankle, |toes| pose.model_position(toes));
        let position = frame.world_position(support);
        let speed_mps = match &foot.previous {
            Some(previous) if frame.time_passes() => {
                level_offset(position, previous.animated).length() / frame.delta_sec
            }
            _ => f32::INFINITY,
        };
        Self {
            stands_in_clip: false,
            body_standing: false,
            other_foot_planted: false,
            has_ball: leg.toes.is_some(),
            leg_reach_m: 0.0,
            ankle,
            support,
            position,
            floor_y: frame.entity_position.y + f64::from(floor_m * frame.entity_scale.y),
            height_m: support.y - floor_m,
            speed_mps,
        }
    }
}

struct FootStep<'a> {
    settings: &'a FootLockSettings,
    frame: &'a LocomotionFrame,
    animated: AnimatedFoot,
    foot: &'a mut FootLock,
}

impl FootStep<'_> {
    fn advance(&mut self) {
        let (settings, delta_sec) = (self.settings, self.frame.delta_sec);
        let contact = self.touches_ground();
        let mut held_off_ground = false;
        match self.foot.phase {
            FootPhase::Locked => held_off_ground = self.keep_or_release_lock(contact),
            FootPhase::Free if contact => self.lock_where_shown(),
            _ => {}
        }
        match self.foot.phase {
            FootPhase::Settling => self.advance_settling(),
            FootPhase::Locked => {
                let foot = &mut *self.foot;
                foot.pin_velocity_mps =
                    foot.pin_velocity_mps * share_left(delta_sec, settings.pin_stop_half_life_sec);
                foot.lock_position = foot
                    .lock_position
                    .translated(foot.pin_velocity_mps * delta_sec);
                self.damp_lift(held_off_ground);
            }
            FootPhase::Free => {
                decay_spring(
                    &mut self.foot.release_offset_m,
                    &mut self.foot.release_velocity_mps,
                    settings.release_half_life_sec,
                    delta_sec,
                );
                self.damp_lift(true);
            }
        }
        self.remember_shown();
    }

    fn touches_ground(&self) -> bool {
        let (settings, animated) = (self.settings, &self.animated);
        if !self.frame.grounded {
            return false;
        }
        if self.frame.uses_clip_contacts {
            return animated.stands_in_clip;
        }
        let contact_height_m = if animated.has_ball {
            settings.ball_contact_height_m
        } else {
            settings.ankle_contact_height_m
        };
        let speed_ratio = if self.foot.is_locked() {
            settings.locked_speed_ratio
        } else {
            1.0
        };
        animated.height_m <= contact_height_m
            && (animated.body_standing
                || animated.speed_mps <= settings.contact_speed_mps * speed_ratio)
    }

    /// Returns true while the lock holds only because the pose just jumped, not because the foot touches the ground.
    fn keep_or_release_lock(&mut self, contact: bool) -> bool {
        let (settings, frame, animated) = (self.settings, self.frame, &self.animated);
        let foot = &mut *self.foot;
        let offset_m = level_offset(foot.lock_position, animated.position);
        if frame.pose_jump_count != foot.lock_pose_jump_count {
            foot.lock_pose_jump_count = frame.pose_jump_count;
            let stance_left_sec = settings.min_stance_sec - foot.locked_sec;
            (foot.pose_jump_hold_sec, foot.pose_jump_hold_reach_m) = if stance_left_sec > 0.0 {
                (stance_left_sec, f32::INFINITY)
            } else if animated.other_foot_planted {
                (settings.pose_jump_hold_sec, settings.pose_jump_hold_reach_m)
            } else {
                (0.0, settings.pose_jump_hold_reach_m)
            };
        }
        let held_after_jump =
            foot.pose_jump_hold_sec > 1e-4 && offset_m.length() < foot.pose_jump_hold_reach_m;
        foot.pose_jump_hold_sec = (foot.pose_jump_hold_sec - frame.delta_sec).max(0.0);
        foot.locked_sec += frame.delta_sec;

        let unlock_distance_m = if animated.body_standing {
            f32::INFINITY
        } else if animated.stands_in_clip {
            settings.unlock_distance_m * settings.clip_contact_reach_ratio
        } else {
            settings.unlock_distance_m
        };
        let holds = contact || held_after_jump || animated.stands_in_clip;
        if !holds || offset_m.length() > unlock_distance_m {
            foot.phase = FootPhase::Free;
            let mut release_m = foot.previous.map_or(offset_m, |previous| {
                level_offset(foot.lock_position, previous.animated)
            });
            foot.release_velocity_mps = (offset_m - release_m) / frame.delta_sec;
            release_m.y = (foot.lock_floor_y - animated.floor_y) as f32;
            foot.release_offset_m = release_m;
        }
        !contact && held_after_jump
    }

    fn lock_where_shown(&mut self) {
        let animated = &self.animated;
        let foot = &mut *self.foot;
        foot.phase = FootPhase::Locked;
        foot.locked_sec = 0.0;
        foot.lock_pose_jump_count = self.frame.pose_jump_count;
        foot.pose_jump_hold_sec = 0.0;
        (foot.lock_position, foot.pin_velocity_mps) = match &foot.previous {
            Some(previous) if animated.body_standing => {
                (previous.shown, previous.shown_velocity_mps)
            }
            _ => (
                animated.position.translated(foot.release_offset_m),
                Vec3::ZERO,
            ),
        };
        foot.lock_floor_y = animated.floor_y + f64::from(foot.release_offset_m.y);
        foot.lock_height_m = animated.height_m;
        foot.release_offset_m = Vec3::ZERO;
        foot.release_velocity_mps = Vec3::ZERO;
    }

    fn advance_settling(&mut self) {
        let (settings, animated) = (self.settings, &self.animated);
        let delta_sec = self.frame.delta_sec;
        let foot = &mut *self.foot;
        let to_lock_m = level_offset(foot.lock_position, animated.position);
        if foot.settle_progress <= 0.0 {
            foot.settle_duration_sec =
                settings.settle_base_sec + settings.settle_sec_per_m * to_lock_m.length();
            foot.settle_height_m = settings.swing_clearance_m;
        }
        foot.settle_progress =
            (foot.settle_progress + delta_sec / foot.settle_duration_sec).min(1.0);
        let progress = foot.settle_progress;
        let start = settings.settle_travel_start_fraction;
        let travel = smooth_ramp((progress - start) / (1.0 - start));
        let previous_offset_m = foot.release_offset_m;
        foot.release_offset_m = to_lock_m * (1.0 - travel);
        foot.release_velocity_mps = (foot.release_offset_m - previous_offset_m) / delta_sec;
        let height = settle_height(progress, settings.settle_lift_fraction);
        let height_rate = settle_height_rate(progress, settings.settle_lift_fraction);
        foot.lift_m = (foot.settle_height_m * height).max(-animated.height_m);
        foot.lift_velocity_mps = foot.settle_height_m * height_rate / foot.settle_duration_sec;
        if progress >= 1.0 {
            foot.phase = FootPhase::Locked;
            foot.lock_position = animated.position;
            foot.lock_floor_y = animated.floor_y;
            foot.lock_height_m = animated.height_m;
            foot.pin_velocity_mps = Vec3::ZERO;
            foot.release_offset_m = Vec3::ZERO;
            foot.release_velocity_mps = Vec3::ZERO;
        }
    }

    fn damp_lift(&mut self, is_off_ground: bool) {
        let (settings, height_m) = (self.settings, self.animated.height_m);
        let grounded = self.frame.grounded;
        let swing_lift_m = match &self.foot.previous {
            Some(previous) if grounded && is_off_ground => self.swing_lift_m(previous),
            _ => 0.0,
        };
        let foot = &mut *self.foot;
        let goal_m = if grounded {
            swing_lift_m.max(-height_m)
        } else {
            swing_lift_m
        };
        let half_life_sec = if grounded && height_m + foot.lift_m < 0.0 {
            settings.out_of_floor_half_life_sec
        } else {
            settings.lift_half_life_sec
        };
        damp_spring(
            &mut foot.lift_m,
            &mut foot.lift_velocity_mps,
            goal_m,
            half_life_sec,
            self.frame.delta_sec,
        );
        foot.lift_m = foot.lift_m.max(0.0);
    }

    /// How far a foot that moves fast over the ground has to rise to clear it.
    fn swing_lift_m(&self, previous: &PreviousFoot) -> f32 {
        let (settings, animated) = (self.settings, &self.animated);
        let delta_sec = self.frame.delta_sec;
        let release_mps = self.foot.release_velocity_mps * Vec3::new(1.0, 0.0, 1.0);
        let animated_mps = level_offset(animated.position, previous.animated) / delta_sec;
        let shown_speed_mps = animated
            .speed_mps
            .max((animated_mps + release_mps).length());
        let swing = smoothstep(
            settings.contact_speed_mps,
            settings.contact_speed_mps * settings.full_swing_speed_ratio,
            shown_speed_mps,
        );
        let sink_mps = (animated.height_m - previous.height_m).min(0.0) / delta_sec;
        let height_ahead_m = (animated.height_m + sink_mps * settings.lift_lookahead_sec).max(0.0);
        (settings.swing_clearance_m * swing - animated.height_m.min(height_ahead_m)).max(0.0)
    }

    fn remember_shown(&mut self) {
        let (animated, delta_sec) = (&self.animated, self.frame.delta_sec);
        let foot = &mut *self.foot;
        let shown = if foot.is_locked() {
            foot.lock_position
        } else {
            animated.position.translated(foot.release_offset_m)
        };
        foot.previous = Some(PreviousFoot {
            shown,
            shown_velocity_mps: foot.previous.map_or(Vec3::ZERO, |previous| {
                level_offset(shown, previous.shown) / delta_sec
            }),
            animated: animated.position,
            height_m: animated.height_m,
        });
        let goal = f32::from(foot.is_locked() && animated.body_standing && animated.has_ball);
        let left = share_left(delta_sec, self.settings.flatten_half_life_sec);
        foot.flatten_weight = mix(goal, foot.flatten_weight, left);
    }

    /// Moves the leg to where the foot is shown. Returns how far the hips have to sink for the leg to reach a foot that is
    /// pinned while the body stands.
    fn place(&self, leg: &Leg, pose: &mut PoseEdit) -> Option<f32> {
        let (animated, foot) = (&self.animated, &*self.foot);
        let locked = foot.is_locked();
        let flattens = animated.has_ball && foot.flatten_weight > 1e-3;
        let released = foot.release_offset_m.length() < 1e-4 && foot.lift_m < 1e-4;
        if !locked && !flattens && released {
            return None;
        }
        let mut offset_m = foot.release_offset_m;
        if locked {
            offset_m = level_offset(foot.lock_position, animated.position);
            offset_m.y = (foot.lock_floor_y - animated.floor_y) as f32;
        }
        offset_m.y += foot.lift_m;
        let frame = self.frame;
        let mut ankle =
            frame.model_position(frame.world_position(animated.ankle).translated(offset_m));
        let animated_rotation = pose.model_rotation(leg.foot);
        let mut foot_rotation = animated_rotation;
        if flattens {
            let weight = foot.flatten_weight.min(1.0);
            let ankle_to_ball = animated.support - animated.ankle;
            let flat_rotation = flat_foot_rotation(pose.skeleton(), leg, ankle_to_ball);
            let flat = Quat::IDENTITY.slerp(flat_rotation, weight);
            let mut ball = ankle + ankle_to_ball;
            ball.y -= weight * (animated.height_m - foot.lock_height_m).max(0.0);
            ankle = ball - flat * ankle_to_ball;
            foot_rotation = flat * foot_rotation;
        }

        let thigh = pose.model_position(leg.thigh);
        let calf = pose.model_position(leg.calf);
        let leg_length_m = (thigh - calf).length() + (calf - animated.ankle).length();
        let reach_m = (leg_length_m * self.settings.pinned_reach_ratio).max(animated.leg_reach_m);
        let mut hips_drop_m = None;
        if locked && animated.body_standing {
            let level_m = (ankle.x - thigh.x).hypot(ankle.z - thigh.z);
            let reached_height_m = (reach_m * reach_m - level_m * level_m).max(0.0).sqrt();
            hips_drop_m = Some(thigh.y - ankle.y - reached_height_m);
        } else if let Some(toes) = leg.toes {
            let ball_to_ankle =
                foot_rotation * animated_rotation.inverse() * (animated.ankle - animated.support);
            let ball = ankle - ball_to_ankle;
            let heel_rise = raise_heel(ball_to_ankle, thigh - ball, reach_m);
            ankle = ball + heel_rise * ball_to_ankle;
            foot_rotation = heel_rise * foot_rotation;
            pose.turn(toes, heel_rise.inverse());
        }
        solve_leg(leg, ankle, foot_rotation, pose);
        hips_drop_m
    }
}

/// Turn about the ball of a planted foot that lifts the heel until the leg reaches the ankle.
fn raise_heel(ball_to_ankle: Vec3, ball_to_thigh: Vec3, reach_m: f32) -> Quat {
    let (foot_m, thigh_m) = (ball_to_ankle.length(), ball_to_thigh.length());
    let axis = ball_to_ankle.cross(ball_to_thigh);
    if (ball_to_ankle - ball_to_thigh).length() <= reach_m || axis.length() < 1e-5 {
        return Quat::IDENTITY;
    }
    let reached_cos =
        (foot_m * foot_m + thigh_m * thigh_m - reach_m * reach_m) / (2.0 * foot_m * thigh_m);
    let posed_cos = ball_to_ankle.dot(ball_to_thigh) / (foot_m * thigh_m);
    let turn_rad = posed_cos.clamp(-1.0, 1.0).acos() - reached_cos.clamp(-1.0, 1.0).acos();
    Quat::angle_axis(turn_rad, axis.normalize())
}

/// Turns a foot to the pitch that it has in the bind pose.
fn flat_foot_rotation(skeleton: &Skeleton, leg: &Leg, ankle_to_ball: Vec3) -> Quat {
    let toes = leg
        .toes
        .map(|toes| &skeleton.joints[toes as usize])
        .filter(|toes| toes.parent == Some(leg.foot));
    let Some(toes) = toes else {
        return Quat::IDENTITY;
    };
    let bind_ankle_to_ball = bind_model_rotation(skeleton, leg.foot) * toes.bind_translation;
    let heading_m = ankle_to_ball.x.hypot(ankle_to_ball.z);
    let bind_heading_m = bind_ankle_to_ball.x.hypot(bind_ankle_to_ball.z);
    if heading_m <= 1e-4 || bind_heading_m <= 1e-4 {
        return Quat::IDENTITY;
    }
    let pitch_rad = ankle_to_ball.y.atan2(heading_m);
    let bind_pitch_rad = bind_ankle_to_ball.y.atan2(bind_heading_m);
    let heading = Vec3::new(ankle_to_ball.x, 0.0, ankle_to_ball.z) / heading_m;
    Quat::angle_axis(bind_pitch_rad - pitch_rad, heading.cross(Vec3::UP))
}
