//! Animation, on made skeletons and on the characters of the content.

mod arm_clearance;
mod foot_lock;
mod foot_placement;
mod graph_files;
mod inertialization;
mod locomotion_adjustment;
mod locomotion_layers;
mod look_and_reach;
mod mannequin;
mod mmd_rig;
mod montages;
mod motion_database;
mod motion_matching;
mod players;
mod retargeting;
mod spring_bone;
mod stage;
mod turn_around;
mod two_bone_ik;
mod visibility;
mod walking;

use plana_anim::locomotion_adjustment::{Leg, LocomotionJoints};
use plana_anim::pose::{JointTransform, compute_model_matrices};
use plana_asset::skeleton::{Joint, Skeleton};
use plana_core::math::{Mat4, Vec3};

const TICK_SEC: f32 = 1.0 / 60.0;

#[track_caller]
fn assert_near(value: f32, expected: f32, margin: f32) {
    assert!(
        (value - expected).abs() <= margin,
        "{value} is not within {margin} of {expected}"
    );
}

fn skeleton(joints: &[(&str, Option<u32>, Vec3)]) -> Skeleton {
    Skeleton {
        joints: joints
            .iter()
            .map(|&(name, parent, bind_translation)| Joint {
                name: name.to_owned(),
                parent,
                bind_translation,
                ..Joint::default()
            })
            .collect(),
        ..Skeleton::default()
    }
}

fn model_matrices(skeleton: &Skeleton, pose: &[JointTransform]) -> Vec<Mat4> {
    let mut model = Vec::new();
    compute_model_matrices(skeleton, pose, &mut model);
    model
}

fn position(model: &[Mat4], joint: u32) -> Vec3 {
    model[joint as usize].w_axis.truncate()
}

fn distance(a: Vec3, b: Vec3) -> f32 {
    (a - b).length()
}

const HIPS: u32 = 0;
const CHEST: u32 = 2;
const LEFT_THIGH: u32 = 3;
const LEFT_FOOT: u32 = 5;
const RIGHT_THIGH: u32 = 6;
const RIGHT_FOOT: u32 = 8;
const LEFT_TOES: u32 = 9;
const RIGHT_TOES: u32 = 10;

/// The ankles are 10 cm above the origin.
fn leg_skeleton() -> Skeleton {
    skeleton(&[
        ("Hips", None, Vec3::new(0.0, 0.95, 0.0)),
        ("Spine", Some(0), Vec3::new(0.0, 0.12, 0.0)),
        ("Chest", Some(1), Vec3::new(0.0, 0.2, 0.0)),
        ("LeftThigh", Some(0), Vec3::new(-0.1, -0.05, 0.0)),
        ("LeftCalf", Some(3), Vec3::new(0.0, -0.4, -0.08)),
        ("LeftFoot", Some(4), Vec3::new(0.0, -0.4, 0.08)),
        ("RightThigh", Some(0), Vec3::new(0.1, -0.05, 0.0)),
        ("RightCalf", Some(6), Vec3::new(0.0, -0.4, -0.08)),
        ("RightFoot", Some(7), Vec3::new(0.0, -0.4, 0.08)),
    ])
}

fn leg_joints() -> LocomotionJoints {
    let leg = |thigh| Leg {
        thigh,
        calf: thigh + 1,
        foot: thigh + 2,
        toes: None,
    };
    LocomotionJoints {
        hips: Some(HIPS),
        spine: Some(1),
        chest: Some(CHEST),
        legs: [Some(leg(LEFT_THIGH)), Some(leg(RIGHT_THIGH))],
        ..LocomotionJoints::default()
    }
}
