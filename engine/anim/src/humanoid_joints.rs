use plana_asset::humanoid::{Avatar, BoneId};
use plana_asset::skeleton::Skeleton;
use plana_core::math::{Quat, Vec3};

use crate::sampling::leg_length_m;

/// The joints of the humanoid bones, and what the bind pose measures.
#[derive(Clone, Debug, Default)]
pub struct HumanoidJoints {
    pub hips: Option<u32>,
    pub spine: Option<u32>,
    pub chest: Option<u32>,
    /// The chest where the avatar maps no upper one.
    pub upper_chest: Option<u32>,
    pub neck: Option<u32>,
    pub head: Option<u32>,
    pub left_eye: Option<u32>,
    pub right_eye: Option<u32>,
    /// Left and right.
    pub legs: [LegJoints; 2],
    /// Left and right.
    pub arms: [ArmJoints; 2],

    /// None without an avatar that maps the bone.
    pub hips_t_pose_rotation: Option<Quat>,
    pub head_t_pose_rotation: Option<Quat>,

    // Of the bind pose, in model space.
    pub leg_length_m: f32,
    pub ankle_height_m: f32,
    pub ball_height_m: f32,
}

#[derive(Clone, Copy, Debug, Default)]
pub struct LegJoints {
    pub thigh: Option<u32>,
    pub calf: Option<u32>,
    pub foot: Option<u32>,
    pub toes: Option<u32>,
}

#[derive(Clone, Copy, Debug, Default)]
pub struct ArmJoints {
    pub upper_arm: Option<u32>,
    pub lower_arm: Option<u32>,
    pub hand: Option<u32>,
}

impl HumanoidJoints {
    pub fn new(skeleton: &Skeleton, avatar: Option<&Avatar>) -> Self {
        let mapped = |bone: BoneId| avatar.and_then(|avatar| avatar.joint_index(bone));
        let mapped_or_named =
            |bone: BoneId, name: &str| mapped(bone).or_else(|| skeleton.find_joint(name));
        let t_pose = |bone: BoneId| {
            let avatar = avatar?;
            avatar.joint_index(bone)?;
            Some(avatar.bone(bone).t_pose_model_rotation)
        };
        let mut joints = Self {
            hips: mapped_or_named(BoneId::Hips, "Hips"),
            spine: mapped(BoneId::Spine),
            chest: mapped(BoneId::Chest),
            upper_chest: mapped(BoneId::UpperChest).or(mapped(BoneId::Chest)),
            neck: mapped(BoneId::Neck),
            head: mapped_or_named(BoneId::Head, "Head"),
            left_eye: mapped(BoneId::LeftEye),
            right_eye: mapped(BoneId::RightEye),
            legs: [
                LegJoints {
                    thigh: mapped_or_named(BoneId::LeftUpperLeg, "LeftThigh"),
                    calf: mapped_or_named(BoneId::LeftLowerLeg, "LeftCalf"),
                    foot: mapped_or_named(BoneId::LeftFoot, "LeftFoot"),
                    toes: mapped(BoneId::LeftToes),
                },
                LegJoints {
                    thigh: mapped_or_named(BoneId::RightUpperLeg, "RightThigh"),
                    calf: mapped_or_named(BoneId::RightLowerLeg, "RightCalf"),
                    foot: mapped_or_named(BoneId::RightFoot, "RightFoot"),
                    toes: mapped(BoneId::RightToes),
                },
            ],
            arms: [
                ArmJoints {
                    upper_arm: mapped(BoneId::LeftUpperArm),
                    lower_arm: mapped(BoneId::LeftLowerArm),
                    hand: mapped(BoneId::LeftHand),
                },
                ArmJoints {
                    upper_arm: mapped(BoneId::RightUpperArm),
                    lower_arm: mapped(BoneId::RightLowerArm),
                    hand: mapped(BoneId::RightHand),
                },
            ],
            hips_t_pose_rotation: t_pose(BoneId::Hips),
            head_t_pose_rotation: t_pose(BoneId::Head),
            ..Self::default()
        };
        joints.measure_leg(skeleton);
        joints
    }

    fn measure_leg(&mut self, skeleton: &Skeleton) {
        let bind = skeleton.bind_model_matrices();
        let position = |joint: u32| -> Vec3 { bind[joint as usize].w_axis.truncate() };
        let left = self.legs[0];
        let (Some(thigh), Some(calf), Some(foot)) = (left.thigh, left.calf, left.foot) else {
            return;
        };
        self.leg_length_m = leg_length_m([thigh, calf, foot].map(position));
        self.ankle_height_m = position(foot).y;
        if let Some(toes) = left.toes {
            self.ball_height_m = position(toes).y;
        }
    }
}
