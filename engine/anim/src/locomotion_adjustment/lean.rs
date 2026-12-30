//! Leans the body into speed changes and up a hill.

use plana_asset::skeleton::Skeleton;
use plana_core::math::{Quat, Vec2, Vec3};

use super::{LEFT, LocomotionAdjustmentState, LocomotionFrame, LocomotionJoints, LocomotionMotion};
use crate::inertialization::{damp_spring, share_left};
use crate::pose::{JointTransform, parent_model_rotation, turn_joint};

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

impl LocomotionAdjustmentState {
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
            let local = if frame.uses_clip_contacts {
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
