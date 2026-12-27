//! Playing the clip of one humanoid on another.

use std::sync::Arc;

use plana_asset::animation::AnimationClip;
use plana_asset::humanoid::{Avatar, BoneId};
use plana_asset::skeleton::Skeleton;
use plana_core::math::{Quat, Vec3, extract_rotation};
use plana_core::reflect::NamedEnum;

use crate::arm_clearance::ArmClearanceRig;
use crate::pose::{JointTransform, compute_model_matrices, safe_inverse_scale};
use crate::sampling::{leg_length_m, sample_clip, write_bind_pose};
use crate::scratch::SamplingScratch;

/// How one skeleton follows another: every mapped bone turns from its T-pose as far as the same bone of the source.
#[derive(Clone, Debug)]
pub struct RetargetRig {
    pub source: Arc<Skeleton>,
    pub leg_length_scale: f32,
    source_hips_bind_m: Vec3,
    target_hips_bind_m: Vec3,
    /// One for each joint of the target.
    joints: Vec<Option<MappedJoint>>,
    arm_clearance: Option<ArmClearanceRig>,
}

#[derive(Clone, Copy, Debug)]
struct MappedJoint {
    is_hips: bool,
    source: u32,
    source_t_pose_inverse: Quat,
    target_t_pose: Quat,
}

struct BoundAvatar {
    hips_m: Vec3,
    leg_length_m: Option<f32>,
}

impl BoundAvatar {
    fn new(skeleton: &Skeleton, avatar: &Avatar) -> Self {
        let bind = skeleton.bind_model_matrices();
        let position = |bone: BoneId| {
            let joint = avatar.joint_index(bone)?;
            Some(bind.get(joint as usize)?.w_axis.truncate())
        };
        let leg = [
            position(BoneId::LeftUpperLeg),
            position(BoneId::LeftLowerLeg),
            position(BoneId::LeftFoot),
        ];
        let hips_height_m = avatar.reference_hips_height_m.max(0.15);
        Self {
            hips_m: position(BoneId::Hips).unwrap_or(Vec3::new(0.0, hips_height_m, 0.0)),
            leg_length_m: match leg {
                [Some(thigh), Some(knee), Some(ankle)] => Some(leg_length_m([thigh, knee, ankle])),
                _ => None,
            },
        }
    }
}

impl RetargetRig {
    pub fn new(
        source: Arc<Skeleton>,
        source_avatar: &Avatar,
        target: &Skeleton,
        target_avatar: &Avatar,
    ) -> Self {
        let source_bind = BoundAvatar::new(&source, source_avatar);
        let target_bind = BoundAvatar::new(target, target_avatar);
        let leg_length_scale = match (source_bind.leg_length_m, target_bind.leg_length_m) {
            (Some(source_m), Some(target_m)) => (target_m / source_m).clamp(0.2, 5.0),
            _ => 1.0,
        };
        let mut joints = vec![None; target.joints.len()];
        for &(_, bone) in BoneId::ALL {
            let (from, to) = (source_avatar.bone(bone), target_avatar.bone(bone));
            let source_joint = from
                .joint_index
                .filter(|&joint| (joint as usize) < source.joints.len());
            let target_joint = to
                .joint_index
                .and_then(|joint| joints.get_mut(joint as usize));
            if let (Some(source), Some(joint)) = (source_joint, target_joint) {
                *joint = Some(MappedJoint {
                    is_hips: bone == BoneId::Hips,
                    source,
                    source_t_pose_inverse: from.t_pose_model_rotation.inverse().normalize(),
                    target_t_pose: to.t_pose_model_rotation.normalize(),
                });
            }
        }
        Self {
            source,
            leg_length_scale,
            source_hips_bind_m: source_bind.hips_m,
            target_hips_bind_m: target_bind.hips_m,
            joints,
            arm_clearance: ArmClearanceRig::new(target_avatar),
        }
    }

    pub fn sample(
        &self,
        target: &Skeleton,
        clip: &AnimationClip,
        time_sec: f32,
        looping: bool,
        pose: &mut Vec<JointTransform>,
        scratch: &mut SamplingScratch,
    ) {
        let SamplingScratch {
            source_pose,
            source_model,
            target_model,
            target_body,
        } = scratch;
        sample_clip(&self.source, clip, time_sec, looping, source_pose);
        compute_model_matrices(&self.source, source_pose, source_model);
        write_bind_pose(target, pose);
        target_model.clear();
        for (index, joint) in target.joints.iter().enumerate() {
            let parent = joint.parent.map(|parent| target_model[parent as usize]);
            let (parent_rotation, parent_scale) = parent.map_or(
                (Quat::IDENTITY, Vec3::splat(1.0)),
                |parent: JointTransform| (parent.rotation, parent.scale),
            );
            let local = &mut pose[index];
            let rotation = if let Some(mapped) = &self.joints[index] {
                let shown = &source_model[mapped.source as usize];
                let from_t_pose =
                    (extract_rotation(shown) * mapped.source_t_pose_inverse).normalize();
                let rotation = (from_t_pose * mapped.target_t_pose).normalize();
                local.rotation = (parent_rotation.inverse() * rotation).normalize();
                if mapped.is_hips {
                    let moved_m =
                        (shown.w_axis.truncate() - self.source_hips_bind_m) * self.leg_length_scale;
                    local.translation = if parent.is_some() {
                        joint.bind_translation
                            + (parent_rotation.inverse() * moved_m)
                                * safe_inverse_scale(parent_scale)
                    } else {
                        self.target_hips_bind_m + moved_m
                    };
                }
                rotation
            } else {
                (parent_rotation * local.rotation).normalize()
            };
            target_model.push(JointTransform {
                translation: parent.map_or(local.translation, |parent| {
                    parent.translation + parent_rotation * (parent_scale * local.translation)
                }),
                rotation,
                scale: parent_scale * local.scale,
            });
        }
        if let Some(arms) = &self.arm_clearance {
            arms.keep_arms_out_of_body(target_model, target_body, pose);
        }
    }
}
