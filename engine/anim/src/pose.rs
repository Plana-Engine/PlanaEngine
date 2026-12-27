//! The pose of a skeleton: where each joint stands against its parent, and in the space of the model.

use plana_asset::skeleton::Skeleton;
use plana_core::math::{Mat4, Quat, Vec3, extract_rotation, normalize_or_identity};

/// A joint against its parent.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct JointTransform {
    pub translation: Vec3,
    pub rotation: Quat,
    pub scale: Vec3,
}

impl Default for JointTransform {
    fn default() -> Self {
        Self::IDENTITY
    }
}

impl JointTransform {
    pub const IDENTITY: Self = Self {
        translation: Vec3::ZERO,
        rotation: Quat::IDENTITY,
        scale: Vec3::splat(1.0),
    };

    pub fn to_matrix(self) -> Mat4 {
        Mat4::from_scale_rotation_translation(self.scale, self.rotation, self.translation)
    }
}

/// `start_m` and `end_m` are in the space of the joint, or of the model once it is posed.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct JointCapsule {
    pub joint: u32,
    pub start_m: Vec3,
    pub end_m: Vec3,
    pub start_radius_m: f32,
    pub end_radius_m: f32,
    pub flat_ends: bool,
}

pub fn bind_pose(skeleton: &Skeleton) -> Vec<JointTransform> {
    skeleton
        .joints
        .iter()
        .map(|joint| JointTransform {
            translation: joint.bind_translation,
            rotation: joint.bind_rotation,
            scale: joint.bind_scale,
        })
        .collect()
}

/// Writes over `model_matrices`, whose memory is used again.
pub fn compute_model_matrices(
    skeleton: &Skeleton,
    local_poses: &[JointTransform],
    model_matrices: &mut Vec<Mat4>,
) {
    assert!(
        local_poses.len() >= skeleton.joints.len(),
        "a pose of {} joints for a skeleton of {}",
        local_poses.len(),
        skeleton.joints.len()
    );
    model_matrices.clear();
    for (joint, pose) in skeleton.joints.iter().zip(local_poses) {
        let local = pose.to_matrix();
        model_matrices.push(match joint.parent {
            Some(parent) => model_matrices[parent as usize] * local,
            None => local,
        });
    }
}

/// Writes over `skinning_matrices`, whose memory is used again.
pub fn compute_skinning_matrices(
    skeleton: &Skeleton,
    model_matrices: &[Mat4],
    skinning_matrices: &mut Vec<Mat4>,
) {
    skinning_matrices.clear();
    skinning_matrices.extend(
        skeleton
            .joints
            .iter()
            .zip(model_matrices)
            .map(|(joint, model)| *model * joint.inverse_bind_matrix),
    );
}

pub fn bind_model_rotation(skeleton: &Skeleton, joint: u32) -> Quat {
    let joint = &skeleton.joints[joint as usize];
    let (mut rotation, mut next) = (joint.bind_rotation, joint.parent);
    while let Some(parent) = next {
        let parent = &skeleton.joints[parent as usize];
        rotation = (parent.bind_rotation * rotation).normalize();
        next = parent.parent;
    }
    rotation
}

/// 1 for a scale near zero.
pub fn safe_inverse_scale(scale: Vec3) -> Vec3 {
    let invert = |scale: f32| {
        if scale.abs() > 1e-5 { 1.0 / scale } else { 1.0 }
    };
    Vec3::new(invert(scale.x), invert(scale.y), invert(scale.z))
}

/// How the parent of a joint stands in the model.
pub fn parent_model_rotation(
    skeleton: &Skeleton,
    local_poses: &[JointTransform],
    joint: u32,
) -> Quat {
    let mut rotation = Quat::IDENTITY;
    let mut next = skeleton.joints[joint as usize].parent;
    while let Some(parent) = next {
        rotation = local_poses[parent as usize].rotation * rotation;
        next = skeleton.joints[parent as usize].parent;
    }
    normalize_or_identity(rotation)
}

/// Turns a joint by a rotation of the space of the model.
pub fn turn_joint(
    skeleton: &Skeleton,
    local_poses: &mut [JointTransform],
    joint: u32,
    model_turn: Quat,
) {
    let parent = parent_model_rotation(skeleton, local_poses, joint);
    let rotation = &mut local_poses[joint as usize].rotation;
    *rotation = normalize_or_identity(parent.inverse() * model_turn * parent * *rotation);
}

/// A pose that is changed joint by joint, with its model matrices kept up to date.
pub struct PoseEdit<'a> {
    skeleton: &'a Skeleton,
    local_poses: &'a mut [JointTransform],
    model_matrices: &'a mut [Mat4],
}

impl<'a> PoseEdit<'a> {
    /// `model_matrices` belong to `local_poses`: see [`compute_model_matrices`].
    pub fn new(
        skeleton: &'a Skeleton,
        local_poses: &'a mut [JointTransform],
        model_matrices: &'a mut [Mat4],
    ) -> Self {
        let joint_count = skeleton.joints.len();
        assert!(
            local_poses.len() >= joint_count && model_matrices.len() >= joint_count,
            "{} poses and {} matrices for a skeleton of {joint_count} joints",
            local_poses.len(),
            model_matrices.len()
        );
        Self {
            skeleton,
            local_poses,
            model_matrices,
        }
    }

    pub fn skeleton(&self) -> &'a Skeleton {
        self.skeleton
    }
    pub fn parent(&self, joint: u32) -> Option<u32> {
        self.skeleton.joints[joint as usize].parent
    }
    pub fn local(&self, joint: u32) -> JointTransform {
        self.local_poses[joint as usize]
    }
    pub fn model_matrix(&self, joint: u32) -> &Mat4 {
        &self.model_matrices[joint as usize]
    }
    pub fn model_position(&self, joint: u32) -> Vec3 {
        self.model_matrices[joint as usize].w_axis.truncate()
    }
    pub fn model_rotation(&self, joint: u32) -> Quat {
        extract_rotation(&self.model_matrices[joint as usize])
    }

    /// What `model_rotation` is against the parent of the joint.
    pub fn to_local_rotation(&self, joint: u32, model_rotation: Quat) -> Quat {
        let parent_rotation = self
            .parent(joint)
            .map_or(Quat::IDENTITY, |parent| self.model_rotation(parent));
        (parent_rotation.inverse() * model_rotation).normalize()
    }

    pub fn blend_local_rotation(&mut self, joint: u32, goal: Quat, weight: f32) {
        let blended = self.local_poses[joint as usize]
            .rotation
            .slerp(goal, weight.clamp(0.0, 1.0));
        self.set_local_rotation(joint, blended);
    }
    pub fn set_local_rotation(&mut self, joint: u32, rotation: Quat) {
        self.local_poses[joint as usize].rotation = rotation;
        self.update_from(joint);
    }
    pub fn set_local_translation(&mut self, joint: u32, translation: Vec3) {
        self.local_poses[joint as usize].translation = translation;
        self.update_from(joint);
    }

    /// Turns a joint by a rotation of the space of the model.
    pub fn turn(&mut self, joint: u32, model_turn: Quat) {
        let turned = (model_turn * self.model_rotation(joint)).normalize();
        self.set_local_rotation(joint, self.to_local_rotation(joint, turned));
    }

    /// Changes several joints and brings the model matrices up to date once, after it.
    pub fn edit_local_poses(&mut self, edit: impl FnOnce(&Skeleton, &mut [JointTransform])) {
        edit(self.skeleton, self.local_poses);
        for joint in 0..self.skeleton.joints.len() as u32 {
            self.update_model_matrix(joint);
        }
    }

    /// Every joint below this one comes later in the list and has a parent at or after it.
    fn update_from(&mut self, joint: u32) {
        self.update_model_matrix(joint);
        for later in joint + 1..self.skeleton.joints.len() as u32 {
            if self.parent(later).is_some_and(|parent| parent >= joint) {
                self.update_model_matrix(later);
            }
        }
    }
    fn update_model_matrix(&mut self, joint: u32) {
        let local = self.local_poses[joint as usize].to_matrix();
        self.model_matrices[joint as usize] = match self.parent(joint) {
            Some(parent) => self.model_matrices[parent as usize] * local,
            None => local,
        };
    }
}
