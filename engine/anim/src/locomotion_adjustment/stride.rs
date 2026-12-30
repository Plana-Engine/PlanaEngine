//! Fits the steps of a clip to the way and the speed of the character.

use plana_core::math::{FloatExt, Quat, Vec2, Vec3, wrap_signed_rad, yaw_rad_of};

use super::{
    LocomotionAdjustmentState, LocomotionFrame, LocomotionJoints, leg_length_m, move_ankle,
    soft_reach_m,
};
use crate::inertialization::{damp_spring, share_left};
use crate::pose::{PoseEdit, safe_inverse_scale};

#[derive(Clone, Copy, Debug)]
pub struct StrideWarpingSettings {
    pub min_stride_ratio: f32,
    pub max_stride_ratio: f32,
    pub min_speed_mps: f32,
    pub half_life_sec: f32,
    /// A clip that goes elsewhere altogether keeps its way.
    pub max_turn_rad: f32,
    pub turn_half_life_sec: f32,
}

impl Default for StrideWarpingSettings {
    fn default() -> Self {
        Self {
            min_stride_ratio: 0.7,
            max_stride_ratio: 1.5,
            min_speed_mps: 0.3,
            half_life_sec: 0.06,
            max_turn_rad: 1.75,
            turn_half_life_sec: 0.1,
        }
    }
}

impl LocomotionAdjustmentState {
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
        let way = Vec3::new(way.x, 0.0, way.y);
        let (mut goal_turn_rad, mut goal_ratio) = (0.0, 1.0);
        if clip_goes && speed_mps >= settings.min_speed_mps {
            goal_ratio = speed_mps / clip_speed_mps;
            let turn_rad = wrap_signed_rad(yaw_rad_of(local) - yaw_rad_of(way));
            if turn_rad.abs() < settings.max_turn_rad {
                // The way of a clip that hardly moves says nothing.
                goal_turn_rad = turn_rad * clip_speed_mps.smoothstep(settings.min_speed_mps, 1.0);
            }
        }
        if frame.time_passes() {
            damp_spring(
                &mut self.stride_turn_rad,
                &mut self.stride_turn_velocity_per_sec,
                goal_turn_rad,
                settings.turn_half_life_sec,
                frame.delta_sec,
            );
        }
        let turn_rad = self.stride_turn_rad;
        let goal_ratio = goal_ratio.clamp(settings.min_stride_ratio, settings.max_stride_ratio);
        let left = share_left(frame.delta_sec.max(0.0), settings.half_life_sec);
        self.stride_ratio = goal_ratio.lerp(self.stride_ratio, left);
        if (self.stride_ratio - 1.0).abs() < 0.01 && turn_rad.abs() < 0.01 {
            return;
        }
        // A leg that turns round its own hip joint keeps its knee as bent as recorded.
        let turn = Quat::from_axis_angle(Vec3::Y, turn_rad);
        // Not along the way of the clip, which is another one at once when clips change.
        let travel = Vec3::new(local.x, 0.0, local.z).normalize_or_zero();
        for leg in joints.legs.iter().flatten() {
            let thigh = pose.model_position(leg.thigh);
            let reach = turn * (pose.model_position(leg.foot) - thigh);
            let wanted = reach + travel * (reach.dot(travel) * (self.stride_ratio - 1.0));
            let reached_m = soft_reach_m(wanted.length(), reach.length(), leg_length_m(leg, pose));
            move_ankle(leg, thigh + wanted.normalize_or_zero() * reached_m, pose);
        }
    }
}
