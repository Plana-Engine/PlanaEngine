//! Sinks the hips over planted feet, after a landing or to crouch.

use std::f32::consts::{E, LN_2};

use plana_core::math::{FloatExt, Vec3};

use super::{
    HipsMove, LocomotionAdjustmentState, LocomotionFrame, LocomotionJoints, move_hips_over_feet,
};
use crate::inertialization::{damp_spring, decay_spring};
use crate::pose::{PoseEdit, safe_inverse_scale};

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

impl LocomotionAdjustmentState {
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
