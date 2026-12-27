use plana_core::math::{Mat4, Vec2};

use crate::mmd_rig_solver::MmdSolveScratch;
use crate::pose::{JointCapsule, JointTransform};

/// Memory that one thread uses again for every character it poses. Nothing in it lasts from one to the next.
#[derive(Default)]
pub struct WorkerScratch {
    pub pose_a: Vec<JointTransform>,
    pub pose_b: Vec<JointTransform>,
    pub pose_c: Vec<JointTransform>,
    pub pose_d: Vec<JointTransform>,
    pub model_matrices: Vec<Mat4>,
    pub cloth_model_matrices: Vec<Mat4>,
    pub cloth_skinning_matrices: Vec<Mat4>,
    /// Empty when nothing but the bones moves the cloth.
    pub cloth_matrices: Vec<Mat4>,
    pub bone_mask: Vec<f32>,
    pub blend_velocities: Vec<Vec2>,
    pub blend_weights: Vec<f32>,
    pub joint_half_life_sec: Vec<f32>,
    pub mmd: MmdSolveScratch,
    pub mmd_ik_enabled: Vec<bool>,
    pub sampling: SamplingScratch,
}

/// What sampling a clip of another skeleton needs. The target is in model space.
#[derive(Default)]
pub struct SamplingScratch {
    pub source_pose: Vec<JointTransform>,
    pub source_model: Vec<Mat4>,
    pub target_model: Vec<JointTransform>,
    pub target_body: Vec<JointCapsule>,
}
