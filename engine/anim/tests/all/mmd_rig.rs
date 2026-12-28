use std::f32::consts::PI;

use plana_anim::mmd_rig_solver::{
    MmdSolveScratch, MmdSolveStats, find_appends_above_humanoid_bones, sample_mmd_ik_enabled,
    solve_mmd_rig,
};
use plana_anim::pose::{JointTransform, bind_pose};
use plana_asset::animation::AnimationClip;
use plana_asset::format::{AnimationChannelRecord, Interpolation, TargetProperty};
use plana_asset::humanoid::{Avatar, BoneId};
use plana_asset::mmd_rig::{AngleLimits, Append, IkChain, IkLink, MmdRig};
use plana_asset::skeleton::Skeleton;
use plana_core::math::{Quat, Vec3};

use crate::{distance, model_matrices, position, skeleton};

const ROOT: u32 = 0;
const HIP: u32 = 1;
const KNEE: u32 = 2;
const ANKLE: u32 = 3;
const LEG_IK: u32 = 4;
const HIP_TWIST: u32 = 5;
const ROOT_FOLLOWER: u32 = 6;

fn append(joint: u32, source: u32, ratio: f32) -> Append {
    Append {
        joint,
        source,
        ratio,
        rotation: false,
        translation: false,
        local: false,
    }
}

fn leg() -> Skeleton {
    let mut leg = skeleton(&[
        ("root", None, Vec3::ZERO),
        ("hip", Some(0), Vec3::new(0.0, 0.9, 0.0)),
        ("knee", Some(1), Vec3::new(0.0, -0.45, 0.0)),
        ("ankle", Some(2), Vec3::new(0.0, -0.40, 0.0)),
        ("leg_ik", Some(0), Vec3::new(0.0, 0.05, 0.0)),
        ("hip_twist", Some(0), Vec3::new(0.2, 0.9, 0.0)),
        ("root_follower", None, Vec3::new(0.0, 0.0, 0.5)),
    ]);
    leg.mmd_rig = MmdRig {
        evaluation_order: (ROOT..=ROOT_FOLLOWER).collect(),
        ik_chains: vec![IkChain {
            ik_joint: LEG_IK,
            effector_joint: ANKLE,
            loop_count: 40,
            limit_angle: 1.0,
            links: vec![
                IkLink {
                    joint: KNEE,
                    limits: Some(AngleLimits::between(
                        Vec3::new(0.0087, 0.0, 0.0),
                        Vec3::new(PI, 0.0, 0.0),
                    )),
                },
                IkLink {
                    joint: HIP,
                    limits: None,
                },
            ],
        }],
        appends: vec![
            Append {
                rotation: true,
                ..append(HIP_TWIST, HIP, 0.5)
            },
            Append {
                translation: true,
                ..append(ROOT_FOLLOWER, ROOT, 1.0)
            },
        ],
    };
    leg
}

fn solve(leg: &Skeleton, ik_enabled: bool, pose: &mut [JointTransform]) -> MmdSolveStats {
    let mut scratch = MmdSolveScratch::default();
    solve_mmd_rig(leg, &[ik_enabled], &[], pose, &mut scratch)
}

#[test]
fn leg_ik_pulls_the_ankle_onto_the_ik_bone_with_the_knee_bending_inside_its_hinge() {
    let leg = leg();
    let goal = Vec3::new(0.05, 0.3, 0.12);
    let mut pose = bind_pose(&leg);
    pose[LEG_IK as usize].translation = goal;
    let stats = solve(&leg, true, &mut pose);
    assert_eq!((stats.ik_chains_solved, stats.ik_chains_disabled), (1, 0));
    assert!(stats.max_ik_error_m < 1e-3);
    assert!(distance(position(&model_matrices(&leg, &pose), ANKLE), goal) < 1e-3);
    let knee = pose[KNEE as usize].rotation;
    assert!(knee.y.abs() < 1e-5 && knee.z.abs() < 1e-5);
    assert!((0.2..=PI).contains(&(2.0 * knee.x.atan2(knee.w))));

    let mut again = bind_pose(&leg);
    again[LEG_IK as usize].translation = goal;
    solve(&leg, true, &mut again);
    assert_eq!(again, pose);

    let far_goal = Vec3::new(0.0, -1.0, 0.6);
    let mut far = bind_pose(&leg);
    far[LEG_IK as usize].translation = far_goal;
    solve(&leg, true, &mut far);
    let model = model_matrices(&leg, &far);
    let hip = position(&model, HIP);
    let stretched = position(&model, ANKLE) - hip;
    assert!(stretched.length() > 0.84);
    assert!(stretched.normalize().dot((far_goal - hip).normalize()) > 0.999);
}

#[test]
fn a_retargeted_pose_keeps_its_legs_when_the_rig_cancels_the_hips_above_them() {
    let (hips, hip_cancel, leg, leg_deform) = (0, 1, 2, 3);
    let mut skeleton = skeleton(&[
        ("hips", None, Vec3::ZERO),
        ("hip_cancel", Some(hips), Vec3::ZERO),
        ("leg", Some(hip_cancel), Vec3::ZERO),
        ("leg_deform", Some(hip_cancel), Vec3::ZERO),
    ]);
    skeleton.mmd_rig = MmdRig {
        evaluation_order: vec![hips, hip_cancel, leg, leg_deform],
        ik_chains: Vec::new(),
        appends: vec![
            Append {
                rotation: true,
                ..append(hip_cancel, hips, -1.0)
            },
            Append {
                rotation: true,
                ..append(leg_deform, leg, 1.0)
            },
        ],
    };
    let mut avatar = Avatar::default();
    avatar.bones[BoneId::Hips as usize].joint_index = Some(hips);
    avatar.bones[BoneId::LeftUpperLeg as usize].joint_index = Some(leg);
    let skipped = find_appends_above_humanoid_bones(&skeleton, &avatar);
    assert_eq!(skipped, [0]);

    let mut pose = bind_pose(&skeleton);
    let bend = Quat::from_axis_angle(Vec3::X, 0.4);
    pose[hips as usize].rotation = Quat::from_axis_angle(Vec3::Y, 1.0);
    pose[leg as usize].rotation = bend;
    let mut scratch = MmdSolveScratch::default();
    solve_mmd_rig(&skeleton, &[], &skipped, &mut pose, &mut scratch);
    assert_eq!(pose[hip_cancel as usize].rotation, Quat::IDENTITY);
    assert!(pose[leg_deform as usize].rotation.dot(bend).abs() > 1.0 - 1e-6);
}

#[test]
fn a_chain_can_be_off_while_append_bones_follow_their_source() {
    let leg = leg();
    let mut pose = bind_pose(&leg);
    pose[LEG_IK as usize].translation = Vec3::new(0.05, 0.3, 0.12);
    pose[HIP as usize].rotation = Quat::from_axis_angle(Vec3::X, 0.8);
    pose[ROOT as usize].translation = Vec3::new(0.1, 0.0, -0.2);
    let stats = solve(&leg, false, &mut pose);
    assert_eq!((stats.ik_chains_solved, stats.ik_chains_disabled), (0, 1));
    assert_eq!(stats.appends_applied, 2);
    assert_eq!(pose[KNEE as usize].rotation, Quat::IDENTITY);
    let expected = Quat::from_axis_angle(Vec3::X, 0.4);
    assert!(pose[HIP_TWIST as usize].rotation.dot(expected).abs() > 1.0 - 1e-6);
    let follower = pose[ROOT_FOLLOWER as usize].translation;
    assert!(distance(follower, Vec3::new(0.1, 0.0, 0.3)) < 1e-6);
}

#[test]
fn the_ik_keys_of_a_clip_hold_until_the_next_key() {
    let rig = leg().mmd_rig;
    let mut clip = AnimationClip {
        duration_sec: 2.0,
        keyframe_times: vec![0.0, 1.0],
        keyframe_values: vec![1.0, 0.0],
        channels: vec![AnimationChannelRecord {
            target_property: TargetProperty::IkEnabled,
            interpolation: Interpolation::Step,
            target_joint_index: LEG_IK,
            sample_count: 2,
            value_arity: 1,
            ..AnimationChannelRecord::default()
        }],
        ..AnimationClip::default()
    };
    let enabled_at = |clip: &AnimationClip, time_sec| {
        let mut enabled = Vec::new();
        sample_mmd_ik_enabled(&rig, clip, time_sec, &mut enabled);
        enabled
    };
    assert_eq!(enabled_at(&clip, 0.5), [true]);
    assert_eq!(enabled_at(&clip, 1.5), [false]);
    clip.channels.clear();
    assert_eq!(enabled_at(&clip, 1.5), [true]);
}

#[test]
fn a_hinge_whose_limits_are_swapped_bends_like_one_in_order() {
    let ordered = leg();
    let mut swapped = leg();
    let limits = AngleLimits::between(Vec3::new(PI, 0.0, 0.0), Vec3::new(0.0087, 0.0, 0.0));
    swapped.mmd_rig.ik_chains[0].links[0].limits = Some(limits);
    let bend = |leg: &Skeleton| {
        let mut pose = bind_pose(leg);
        let ik_bone = leg.mmd_rig.ik_chains[0].ik_joint as usize;
        pose[ik_bone].translation = Vec3::new(0.05, 0.3, 0.12);
        assert_eq!(solve(leg, true, &mut pose).ik_chains_solved, 1);
        pose
    };
    assert_eq!(bend(&swapped), bend(&ordered));
}
