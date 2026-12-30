//! Corrects the pose of a walking character: leans into speed changes, sinks after a landing, fits the stride to the speed
//! and holds planted feet where they stand.

use std::f32::consts::{E, LN_2};

use plana_asset::skeleton::Skeleton;
use plana_core::math::{FloatExt, Mat3, Quat, Vec2, Vec3, WorldPosition, yaw_rad_of};

use crate::foot_placement::rise_along_slope_m;
use crate::inertialization::{damp_spring, decay_spring, share_left};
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
    /// Height of the ball joint, or of the ankle on a foot without toes.
    pub swing_clearance_m: f32,
    pub settle_step_distance_m: f32,
    pub settle_lift_m: f32,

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
    pub swing_half_life_sec: f32,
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
            settle_lift_m: 0.06,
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
            swing_half_life_sec: 0.04,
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
    pub turn_half_life_sec: f32,
}

impl Default for StrideWarpingSettings {
    fn default() -> Self {
        Self {
            min_stride_ratio: 0.7,
            max_stride_ratio: 1.5,
            min_speed_mps: 0.3,
            half_life_sec: 0.06,
            turn_half_life_sec: 0.1,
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
    /// How much longer than recorded the steps of motion matching are. None while the blend space plays.
    pub recorded_stride_scale: Option<f32>,
    /// From the way of the clip to the way the character goes, while motion matching plays.
    pub way_off_rad: f32,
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
            recorded_stride_scale: None,
            way_off_rad: 0.0,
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
    lock_floor_y: f64,
    lock_height_m: f32,
    heel_rise: Quat,
    /// 0 for a foot that stands, 1 for one that has left the ground for a moment.
    swing_weight: f32,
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
    posed: WorldPosition,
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

fn level_offset(to: WorldPosition, from: WorldPosition) -> Vec3 {
    let offset = to.offset_from(from).as_vec3();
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
        let moved = frame.entity_position.offset_from(last_position).as_vec3();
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
            let motion = if frame.grounded {
                *motion
            } else {
                LocomotionMotion::default()
            };
            let uphill_rad = self.uphill_lean_rad(settings, frame, motion.velocity_mps);
            let clip_leans = frame.uses_clip_contacts || frame.recorded_stride_scale.is_some();
            let local = if clip_leans {
                Vec3::ZERO
            } else {
                frame.entity_rotation.inverse() * motion.acceleration_mps2
            };
            let max_rad = settings.max_lean_deg.to_radians();
            let lean_rad = |acceleration_mps2: f32| {
                (acceleration_mps2 * settings.lean_deg_per_mps2.to_radians())
                    .clamp(-max_rad, max_rad)
            };
            let goal_rad = Vec2::new(
                lean_rad(local.dot(Vec3::X)),
                lean_rad(local.dot(Vec3::NEG_Z)),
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
            let tilt = Quat::from_axis_angle(Vec3::NEG_Z, body_rad);
            tilt_body_about_floor(skeleton, local_poses, hips, tilt);
            upper_body_rad -= body_rad;
        }
        let lean = Quat::from_axis_angle(Vec3::NEG_Z, upper_body_rad)
            * Quat::from_axis_angle(LEFT, forward_rad);
        let chest = joints.chest.filter(|&chest| chest != spine);
        let spine_share = if chest.is_some() {
            settings.spine_fraction.clamp(0.0, 1.0)
        } else {
            1.0
        };
        for (joint, share) in [(Some(spine), spine_share), (chest, 1.0 - spine_share)] {
            if let Some(joint) = joint {
                let turn = Quat::IDENTITY.slerp(lean, share);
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
        self.climb_velocity_mps = velocity_mps.lerp(self.climb_velocity_mps, left);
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
        Vec2::new(local.dot(Vec3::X), local.dot(Vec3::NEG_Z)) * (lean_rad / speed_mps)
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
            if frame.grounded && self.fall_speed_mps > 0.0 {
                self.landing_drop_velocity_mps =
                    -landing_kick_mps(settings, self.fall_speed_mps, velocity_mps);
            } else {
                decay_spring(
                    &mut self.landing_drop_m,
                    &mut self.landing_drop_velocity_mps,
                    settings.recover_half_life_sec,
                    frame.delta_sec,
                );
            }
            self.fall_speed_mps = if frame.grounded {
                0.0
            } else {
                (-velocity_mps.y).max(0.0)
            };
        }
        if self.landing_drop_m.abs() < 1e-4 {
            return;
        }
        let offset = Vec3::Y * self.landing_drop_m * safe_inverse_scale(frame.entity_scale);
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
        let offset = Vec3::Y * -hips_drop_m - Vec3::NEG_Z * settings.hips_back_m;
        let hips_move = HipsMove {
            offset: offset * self.crouch * safe_inverse_scale(frame.entity_scale),
            spine_bend_rad: bend_rad,
            head_up_rad: bend_rad * settings.head_up_fraction,
            arm_hang_ratio: settings.arm_hang_ratio,
        };
        move_hips_over_feet(&hips_move, joints, pose);
    }

    /// Lengthens the steps of a clip that is slower than the character, and turns them to `way`.
    pub fn warp_stride(
        &mut self,
        settings: &StrideWarpingSettings,
        frame: &LocomotionFrame,
        velocity_mps: Vec3,
        way: Vec2,
        clip_speed_mps: f32,
        joints: &LocomotionJoints,
        pose: &mut PoseEdit,
    ) {
        let local = (frame.entity_rotation.inverse() * velocity_mps)
            * safe_inverse_scale(frame.entity_scale);
        let speed_mps = local.x.hypot(local.z);
        let clip_goes = frame.grounded && clip_speed_mps > 0.1;
        let recorded_stride_scale = frame.recorded_stride_scale.filter(|_| clip_goes);
        if frame.time_passes() {
            // The way of a clip that hardly moves says nothing.
            let weight = clip_speed_mps.smoothstep(settings.min_speed_mps, 1.0);
            damp_spring(
                &mut self.stride_turn_rad,
                &mut self.stride_turn_velocity_per_sec,
                recorded_stride_scale.map_or(0.0, |_| frame.way_off_rad * weight),
                settings.turn_half_life_sec,
                frame.delta_sec,
            );
        }
        let way = Vec3::new(way.x, 0.0, way.y);
        let clip_direction = Quat::from_axis_angle(Vec3::Y, -self.stride_turn_rad) * way;
        let (mut turn_rad, mut goal_ratio) = (self.stride_turn_rad, 1.0);
        if let Some(stride_scale) = recorded_stride_scale {
            let shown_velocity_mps = way * (clip_speed_mps * stride_scale);
            goal_ratio = stride_scale * self.uphill_stride_ratio(frame, shown_velocity_mps);
        } else if clip_goes && speed_mps >= settings.min_speed_mps {
            goal_ratio = speed_mps / clip_speed_mps;
            turn_rad += yaw_rad_of(local) - yaw_rad_of(way);
        }
        let goal_ratio = goal_ratio.clamp(settings.min_stride_ratio, settings.max_stride_ratio);
        let left = share_left(frame.delta_sec.max(0.0), settings.half_life_sec);
        self.stride_ratio = goal_ratio.lerp(self.stride_ratio, left);
        if (self.stride_ratio - 1.0).abs() < 0.01 && turn_rad.abs() < 0.01 {
            return;
        }
        // A leg that turns round its own hip joint keeps its knee as bent as recorded.
        let turn = Quat::from_axis_angle(Vec3::Y, turn_rad);
        for leg in joints.legs.iter().flatten() {
            let thigh = pose.model_position(leg.thigh);
            let reach = pose.model_position(leg.foot) - thigh;
            let longer_m = reach.dot(clip_direction) * (self.stride_ratio - 1.0);
            let target = thigh + turn * (reach + clip_direction * longer_m);
            move_ankle(leg, target, pose);
        }
    }

    /// A character that goes up a slope covers less level ground than its clip does.
    fn uphill_stride_ratio(&self, frame: &LocomotionFrame, clip_velocity_mps: Vec3) -> f32 {
        let clip_speed_mps = clip_velocity_mps.length();
        let way = clip_velocity_mps / clip_speed_mps;
        let rises = frame
            .foot_ground_normal
            .map(|normal| rise_along_slope_m(normal, way));
        let rise = rises[0].min(rises[1]).max(0.0);
        let level_speed_mps = self.climb_velocity_mps.x.hypot(self.climb_velocity_mps.z);
        (level_speed_mps / clip_speed_mps).clamp(1.0 / (1.0 + rise * rise), 1.0)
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
                offset: Vec3::Y * -self.pinned_hips_drop_m,
                ..HipsMove::default()
            };
            move_hips_over_feet(&hips_move, joints, pose);
        }
        let mut needed_drop_m = f32::NEG_INFINITY;
        for (side, leg) in joints.legs.iter().enumerate() {
            let Some(leg) = leg else {
                continue;
            };
            let foot = &mut self.feet[side];
            let ankle = pose.model_position(leg.foot);
            let raised_thigh = pose.model_position(leg.thigh) + Vec3::Y * self.pinned_hips_drop_m;
            let animated = AnimatedFoot {
                stands_in_clip: frame.clip_contacts[side],
                body_standing,
                leg_reach_m: leg_reach_m(leg, settings, pose).max((raised_thigh - ankle).length()),
                ..AnimatedFoot::measure(leg, frame, side, foot, pose)
            };
            let mut step = FootStep {
                settings,
                frame,
                animated,
                foot,
            };
            if frame.time_passes() {
                step.advance(step.is_in_reach(leg, pose));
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
    kick_mps * 1.0_f32.lerp(settings.running_scale, running * (1.0 - hard))
}

/// Where the clip puts a foot this tick.
#[derive(Clone, Copy)]
struct AnimatedFoot {
    stands_in_clip: bool,
    body_standing: bool,
    has_ball: bool,
    finds_ground: bool,
    leg_reach_m: f32,
    ankle: Vec3,
    rotation: Quat,
    /// The ball of the foot, or the ankle of a foot without toes.
    support: Vec3,
    position: WorldPosition,
    /// The support before the ground tilts the foot: rough ground must not make a standing foot look fast.
    posed: WorldPosition,
    floor_y: f64,
    height_m: f32,
    speed_mps: f32,
}

impl AnimatedFoot {
    fn measure(
        leg: &Leg,
        frame: &LocomotionFrame,
        side: usize,
        foot: &FootLock,
        pose: &PoseEdit,
    ) -> Self {
        let floor_m = frame.foot_floor_m[side];
        let FootOnGround { ankle, rotation } =
            frame.foot_on_ground[side].unwrap_or_else(|| FootOnGround {
                ankle: pose.model_position(leg.foot),
                rotation: pose.model_rotation(leg.foot),
            });
        let support = ankle + ankle_to_ball(leg, rotation, pose);
        let position = frame.world_position(support);
        let posed = frame.world_position(pose.model_position(leg.toes.unwrap_or(leg.foot)));
        let speed_mps = match &foot.previous {
            Some(previous) if frame.time_passes() => {
                level_offset(posed, previous.posed).length() / frame.delta_sec
            }
            _ => f32::INFINITY,
        };
        Self {
            stands_in_clip: false,
            body_standing: false,
            has_ball: leg.toes.is_some(),
            finds_ground: frame.foot_on_ground[side].is_some(),
            leg_reach_m: 0.0,
            ankle,
            rotation,
            support,
            position,
            posed,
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
    fn advance(&mut self, is_in_reach: bool) {
        let (settings, delta_sec) = (self.settings, self.frame.delta_sec);
        let contact = is_in_reach && self.touches_ground();
        match self.foot.phase {
            FootPhase::Locked => self.keep_or_release_lock(contact, is_in_reach),
            FootPhase::Free if contact => self.lock_where_shown(),
            _ => {}
        }
        match self.foot.phase {
            FootPhase::Settling => self.advance_settling(),
            FootPhase::Locked => {
                let foot = &mut *self.foot;
                foot.pin_velocity_mps *= share_left(delta_sec, settings.pin_stop_half_life_sec);
                foot.lock_position = foot
                    .lock_position
                    .translated(foot.pin_velocity_mps * delta_sec);
                self.damp_lift(false);
            }
            FootPhase::Free => {
                decay_spring(
                    &mut self.foot.release_offset_m,
                    &mut self.foot.release_velocity_mps,
                    settings.release_half_life_sec,
                    delta_sec,
                );
                self.damp_lift(true);
                let left = share_left(delta_sec, settings.swing_half_life_sec);
                self.foot.heel_rise = Quat::IDENTITY.slerp(self.foot.heel_rise, left);
            }
        }
        let swings = f32::from(self.foot.phase == FootPhase::Free && self.animated.finds_ground);
        let left = share_left(delta_sec, settings.swing_half_life_sec);
        self.foot.swing_weight = swings.lerp(self.foot.swing_weight, left);
        self.remember_shown();
    }

    /// Whether a leg that walks gets the ball of its foot to where it stands. Only a foot that stands already lifts its
    /// heel for it.
    fn is_in_reach(&self, leg: &Leg, pose: &PoseEdit) -> bool {
        const SLACK_M: f32 = 0.02;
        let animated = &self.animated;
        let mut ankle = self.shown_ankle();
        if self.foot.is_locked() {
            let ball_to_ankle = -ankle_to_ball(leg, animated.rotation, pose);
            let heel_rise = self.needed_heel_rise(leg, ankle, ball_to_ankle, pose);
            ankle += heel_rise * ball_to_ankle - ball_to_ankle;
        }
        let away_m = (ankle - pose.model_position(leg.thigh)).length();
        animated.body_standing || away_m < animated.leg_reach_m + SLACK_M
    }

    /// Turn about the ball of a planted foot that lifts the heel until the leg reaches the ankle.
    fn needed_heel_rise(
        &self,
        leg: &Leg,
        ankle: Vec3,
        ball_to_ankle: Vec3,
        pose: &PoseEdit,
    ) -> Quat {
        const LEAST_ANKLE_BEND_RAD: f32 = 0.45;
        let reach_m = self.animated.leg_reach_m;
        let ball_to_thigh = pose.model_position(leg.thigh) - (ankle - ball_to_ankle);
        let (foot_m, thigh_m) = (ball_to_ankle.length(), ball_to_thigh.length());
        let axis = ball_to_ankle.cross(ball_to_thigh);
        if (ball_to_ankle - ball_to_thigh).length() <= reach_m || axis.length() < 1e-5 {
            return Quat::IDENTITY;
        }
        let reached_cos =
            (foot_m * foot_m + thigh_m * thigh_m - reach_m * reach_m) / (2.0 * foot_m * thigh_m);
        let posed_cos = ball_to_ankle.dot(ball_to_thigh) / (foot_m * thigh_m);
        let reached_rad = reached_cos.clamp(-1.0, 1.0).acos();
        let turn_rad = posed_cos.clamp(-1.0, 1.0).acos() - reached_rad.max(LEAST_ANKLE_BEND_RAD);
        Quat::from_axis_angle(axis.normalize(), turn_rad.max(0.0))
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

    fn keep_or_release_lock(&mut self, contact: bool, is_in_reach: bool) {
        let (settings, frame, animated) = (self.settings, self.frame, &self.animated);
        let foot = &mut *self.foot;
        let offset_m = level_offset(foot.lock_position, animated.position);
        let unlock_distance_m = if animated.body_standing {
            f32::INFINITY
        } else if animated.stands_in_clip {
            settings.unlock_distance_m * settings.clip_contact_reach_ratio
        } else {
            settings.unlock_distance_m
        };
        let holds = contact || is_in_reach && animated.stands_in_clip;
        if !holds || offset_m.length() > unlock_distance_m {
            foot.phase = FootPhase::Free;
            let mut release_m = foot.previous.map_or(offset_m, |previous| {
                level_offset(foot.lock_position, previous.animated)
            });
            foot.release_velocity_mps = (offset_m - release_m) / frame.delta_sec;
            release_m.y = (foot.lock_floor_y - animated.floor_y) as f32;
            foot.release_offset_m = release_m;
        }
    }

    fn lock_where_shown(&mut self) {
        let animated = &self.animated;
        let foot = &mut *self.foot;
        foot.phase = FootPhase::Locked;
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
            foot.settle_height_m = settings.settle_lift_m;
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
        let swing = shown_speed_mps.smoothstep(
            settings.contact_speed_mps,
            settings.contact_speed_mps * settings.full_swing_speed_ratio,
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
            posed: animated.posed,
            height_m: animated.height_m,
        });
        let goal = f32::from(foot.is_locked() && animated.body_standing && animated.has_ball);
        let left = share_left(delta_sec, self.settings.flatten_half_life_sec);
        foot.flatten_weight = goal.lerp(foot.flatten_weight, left);
    }

    fn shown_ankle(&self) -> Vec3 {
        let (animated, foot, frame) = (&self.animated, &*self.foot, self.frame);
        let mut offset_m = foot.release_offset_m;
        if foot.is_locked() {
            offset_m = level_offset(foot.lock_position, animated.position);
            offset_m.y = (foot.lock_floor_y - animated.floor_y) as f32;
        }
        offset_m.y += foot.lift_m;
        frame.model_position(frame.world_position(animated.ankle).translated(offset_m))
    }

    /// Moves the leg to where the foot is shown. Returns how far the hips have to sink for the leg to reach a foot that is
    /// pinned while the body stands.
    fn place(&mut self, leg: &Leg, pose: &mut PoseEdit) -> Option<f32> {
        let (animated, foot) = (self.animated, *self.foot);
        let locked = foot.is_locked();
        let flattens = animated.has_ball && foot.flatten_weight > 1e-3;
        let released = foot.release_offset_m.length() < 1e-4 && foot.lift_m < 1e-4;
        if !animated.finds_ground && !locked && !flattens && released {
            return None;
        }
        let mut ankle = self.shown_ankle();
        let mut foot_rotation = animated.rotation;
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
        let reach_m = animated.leg_reach_m;
        let mut hips_drop_m = None;
        if locked && animated.body_standing {
            let level_m = (ankle.x - thigh.x).hypot(ankle.z - thigh.z);
            let reached_height_m = (reach_m * reach_m - level_m * level_m).max(0.0).sqrt();
            hips_drop_m = Some(thigh.y - ankle.y - reached_height_m);
        }
        let ball_to_ankle = -ankle_to_ball(leg, foot_rotation, pose);
        if locked {
            self.foot.heel_rise = self.needed_heel_rise(leg, ankle, ball_to_ankle, pose);
        }
        let heel_rise = self.foot.heel_rise;
        ankle += heel_rise * ball_to_ankle - ball_to_ankle;
        let posed_m = (pose.model_position(leg.foot) - thigh).length();
        let wanted = ankle - thigh;
        let wanted_m = wanted.length().max(1e-4);
        let shown_m = wanted_m.lerp(soft_reach_m(wanted_m, posed_m, reach_m), foot.swing_weight);
        ankle = thigh + wanted * (shown_m / wanted_m);
        if let Some(toes) = leg.toes {
            pose.turn(toes, heel_rise.inverse());
        }
        solve_leg(leg, ankle, heel_rise * foot_rotation, pose);
        hips_drop_m
    }
}

fn leg_reach_m(leg: &Leg, settings: &FootLockSettings, pose: &PoseEdit) -> f32 {
    let [thigh, calf, foot] =
        [leg.thigh, leg.calf, leg.foot].map(|joint| pose.model_position(joint));
    ((thigh - calf).length() + (calf - foot).length()) * settings.pinned_reach_ratio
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
    Quat::from_axis_angle(heading.cross(Vec3::Y), bind_pitch_rad - pitch_rad)
}
