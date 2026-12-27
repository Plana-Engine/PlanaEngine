use std::sync::Arc;

use plana_anim::retarget::RetargetRig;
use plana_anim::scratch::SamplingScratch;
use plana_asset::animation::AnimationClip;
use plana_asset::format::{AnimationChannelRecord, Interpolation, TargetProperty};
use plana_asset::humanoid::{Avatar, BodyShape, BoneId};
use plana_asset::skeleton::{Joint, Skeleton};
use plana_core::math::{Quat, Vec3};

use crate::{assert_near, distance, model_matrices, position};

const ARM_M: f32 = 0.2;
const HAND_RADIUS_M: f32 = 0.03;

#[derive(Default)]
struct Rig {
    skeleton: Skeleton,
    avatar: Avatar,
}

impl Rig {
    /// Hips at the origin and two straight arms that hang down from the shoulders.
    fn new(shoulder_m: f32, body_radius_m: f32) -> Self {
        let mut rig = Self::default();
        let hips = rig.add_bone(BoneId::Hips, None, Vec3::ZERO);
        for (bones, side_m) in [
            (
                [BoneId::LeftUpperArm, BoneId::LeftLowerArm, BoneId::LeftHand],
                -shoulder_m,
            ),
            (
                [
                    BoneId::RightUpperArm,
                    BoneId::RightLowerArm,
                    BoneId::RightHand,
                ],
                shoulder_m,
            ),
        ] {
            let down = Vec3::new(0.0, -ARM_M, 0.0);
            let [upper, lower, hand] = bones;
            let shoulder = rig.add_bone(upper, Some(hips), Vec3::new(side_m, 2.0 * ARM_M, 0.0));
            let elbow = rig.add_bone(lower, Some(shoulder), down);
            rig.add_bone(hand, Some(elbow), down);
            rig.avatar.body_shapes.push(BodyShape {
                bone: hand,
                start_m: Vec3::ZERO,
                end_m: Vec3::ZERO,
                start_radius_m: HAND_RADIUS_M,
                end_radius_m: HAND_RADIUS_M,
                flat_ends: false,
            });
        }
        rig.avatar.body_shapes.push(BodyShape {
            bone: BoneId::Hips,
            start_m: Vec3::new(0.0, -0.1, 0.0),
            end_m: Vec3::new(0.0, 0.1, 0.0),
            start_radius_m: body_radius_m,
            end_radius_m: body_radius_m,
            flat_ends: false,
        });
        rig
    }

    fn add_bone(&mut self, bone: BoneId, parent: Option<u32>, bind_translation: Vec3) -> u32 {
        let joint = self.skeleton.joints.len() as u32;
        self.skeleton.joints.push(Joint {
            name: bone.vrm_name().to_owned(),
            parent,
            bind_translation,
            ..Joint::default()
        });
        self.avatar.bones[bone as usize].joint_index = Some(joint);
        joint
    }
}

/// The left and the right hand of the target after it plays a clip in which the source stands in its bind pose, turned
/// at the shoulders.
fn hands_playing_on(target: &Rig, swing_rad: f32) -> [Vec3; 2] {
    let source = Rig::new(0.25, 0.1);
    let swing = Quat::from_axis_angle(Vec3::RIGHT, swing_rad);
    let channel = |bone| AnimationChannelRecord {
        target_joint_index: source.avatar.joint_index(bone).unwrap(),
        target_property: TargetProperty::Rotation,
        interpolation: Interpolation::Linear,
        sample_count: 1,
        value_arity: 4,
        ..AnimationChannelRecord::default()
    };
    let clip = AnimationClip {
        duration_sec: 1.0,
        keyframe_times: vec![0.0],
        keyframe_values: vec![swing.x, swing.y, swing.z, swing.w],
        channels: [BoneId::LeftUpperArm, BoneId::RightUpperArm]
            .map(channel)
            .to_vec(),
        ..AnimationClip::default()
    };
    let rig = RetargetRig::new(
        Arc::new(source.skeleton),
        &source.avatar,
        &target.skeleton,
        &target.avatar,
    );
    let mut pose = Vec::new();
    let mut scratch = SamplingScratch::default();
    rig.sample(&target.skeleton, &clip, 0.0, false, &mut pose, &mut scratch);
    let model = model_matrices(&target.skeleton, &pose);
    [BoneId::LeftHand, BoneId::RightHand]
        .map(|hand| position(&model, target.avatar.joint_index(hand).unwrap()))
}

#[test]
fn a_retargeted_clip_keeps_the_hands_of_a_wide_body_outside_it_and_close_to_it() {
    const BODY_RADIUS_M: f32 = 0.15;
    let [left, right] = hands_playing_on(&Rig::new(0.12, BODY_RADIUS_M), 0.0);
    assert!(right.x >= BODY_RADIUS_M + HAND_RADIUS_M - 0.002);
    assert!(right.x < BODY_RADIUS_M + HAND_RADIUS_M + 0.017);
    assert_near(left.x, -right.x, 1e-4);
    assert_near(right.z, 0.0, 1e-4);
}

#[test]
fn a_retargeted_clip_leaves_arms_that_touch_nothing_as_they_are() {
    let [_, right] = hands_playing_on(&Rig::new(0.12, 0.05), 0.0);
    assert_near(right.x, 0.12, 1e-5);
    assert_near(right.y, 0.0, 1e-5);
}

#[test]
fn an_arm_that_swings_through_a_skirt_under_its_shoulder_is_pushed_without_a_jerk() {
    const STEP_RAD: f32 = 0.02;
    let mut target = Rig::new(0.12, 0.12);
    target.avatar.body_shapes.push(BodyShape {
        bone: BoneId::Hips,
        start_m: Vec3::new(0.12, 0.1, 0.0),
        end_m: Vec3::new(0.12, -0.1, 0.0),
        start_radius_m: 0.1,
        end_radius_m: 0.15,
        flat_ends: true,
    });
    let hands =
        (0..100_u8).map(|step| hands_playing_on(&target, -1.0 + f32::from(step) * STEP_RAD)[1]);
    let hands: Vec<Vec3> = hands.collect();
    for (step, pair) in hands.windows(2).enumerate() {
        let moved_m = distance(pair[0], pair[1]);
        assert!(
            moved_m < 3.0 * STEP_RAD * 2.0 * ARM_M,
            "step {step}: {moved_m} m"
        );
    }
}
