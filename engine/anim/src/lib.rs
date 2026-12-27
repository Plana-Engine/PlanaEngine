//! Turns clips into the pose of a character and corrects that pose for the ground it stands on.

pub mod arm_clearance;
pub mod clip_channels;
pub mod clips;
pub mod components;
pub mod evaluation;
pub mod graph;
pub mod humanoid_joints;
pub mod inertialization;
pub mod locomotion_adjustment;
pub mod mmd_rig_solver;
pub mod motion;
pub mod pose;
pub mod retarget;
pub mod runtime;
pub mod sampling;
pub mod scratch;
pub mod spring_bone;
pub mod spring_bone_rig;
pub mod turn_around;
pub mod two_bone_ik;
