use plana_core::math::Mat4;

use crate::mmd_rig_solver::MmdSolveScratch;
use crate::pose::JointTransform;
use crate::retarget::ModelJoint;

/// Memory that one thread uses again for every character it poses. Nothing in it lasts from one to the next.
#[derive(Default)]
pub struct WorkerScratch {
    pub pose_a: Vec<JointTransform>,
    pub pose_b: Vec<JointTransform>,
    pub pose_c: Vec<JointTransform>,
    pub pose_d: Vec<JointTransform>,
    pub model_matrices: Vec<Mat4>,
    pub bone_mask: Vec<f32>,
    pub blend_weights: Vec<f32>,
    pub joint_half_life_sec: Vec<f32>,
    pub mmd: MmdSolveScratch,
    pub mmd_ik_enabled: Vec<bool>,
    pub sampling: SamplingScratch,
}

/// What sampling a clip of another skeleton needs.
#[derive(Default)]
pub struct SamplingScratch {
    pub source_pose: Vec<JointTransform>,
    pub source_model: Vec<Mat4>,
    pub target_model: Vec<ModelJoint>,
}
