use plana_asset::cloth_folds::{
    ClothFolds, ClothFoldsHeader, Fabric, FoldArmBones, FoldBones, FoldLegBones,
};
use plana_asset::fold_poses::{BodySide, FoldExample, FoldParts, FoldPose, fold_examples};
use plana_core::math::{Quat, Vec3};
use plana_core::uuid::Uuid;

const JOINT_COUNT: usize = 12;
const HIPS: usize = 0;

/// The joints: hips, chest, then upper arm, forearm, thigh, shin and foot of each side. The mesh rests with straight
/// arms to the sides.
fn garment() -> ClothFolds {
    let arm = |upper, to_side: f32| FoldArmBones {
        upper,
        lower: upper + 1,
        upper_direction: [to_side, 0.0, 0.0],
        lower_direction: [to_side, 0.0, 0.0],
    };
    let leg = |upper| FoldLegBones {
        upper,
        lower: upper + 1,
        foot: upper + 2,
    };
    ClothFolds {
        logical_path: String::new(),
        content_hash: Uuid::from_seed(1, 0),
        header: ClothFoldsHeader {
            fabric: Fabric::Cotton,
            covers_arms_and_waist: 1,
            covers_legs: 1,
            layer_count: 1,
            tile_count: 1,
            bones: FoldBones {
                hips: HIPS as u32,
                chest: 1,
                arms: [arm(2, -1.0), arm(7, 1.0)],
                legs: [leg(4), leg(9)],
            },
        },
        examples: fold_examples(FoldParts {
            arms_and_waist: true,
            legs: true,
        }),
        entry_starts: Vec::new(),
        entries: Vec::new(),
        atlas: Vec::new(),
    }
}

/// The turns of the joints of a body that stands as in the pose, turned as a whole by `body`.
fn turns_in(pose: FoldPose, body: Quat) -> [Quat; JOINT_COUNT] {
    let mut turns = [body; JOINT_COUNT];
    let hips = body * Quat::from_scaled_axis(pose.waist_turn());
    turns[HIPS] = hips;
    for (side, first) in BodySide::BOTH.into_iter().zip([2, 7]) {
        turns[first] = body * side.mirror(pose.upper_arm_turn());
        turns[first + 1] = turns[first] * side.mirror(pose.forearm_turn());
        turns[first + 2] = hips;
        turns[first + 3] = hips * pose.knee_turn();
        turns[first + 4] = turns[first + 3] * pose.foot_turn();
    }
    turns
}

#[test]
fn a_body_that_stands_as_in_an_example_is_that_example_alone() {
    let garment = garment();
    let body = Quat::from_scaled_axis(Vec3::new(0.3, 2.0, -0.4));
    for example in &garment.examples {
        let turns = turns_in(example.pose, body);
        let weights = garment.weigh_examples(|joint| turns[joint as usize]);
        for (other, weight) in garment.examples.iter().zip(weights) {
            let is_part = other.pose == example.pose
                || other.pose == FoldPose::Rest
                || matches!((example.pose, other.pose),
                    (FoldPose::WaistAside { lean, .. }, FoldPose::Waist { lean: alone, twist: 0 })
                        if lean == alone);
            let expected = if is_part { 1.0 } else { 0.0 };
            assert!(
                (weight - expected).abs() < 2e-3,
                "{:?} holds {weight} of {other:?}",
                example.pose
            );
        }
    }
}

#[test]
fn a_bend_between_two_examples_is_shared_by_them() {
    let garment = garment();
    let mut turns = turns_in(FoldPose::Rest, Quat::IDENTITY);
    // The left knee.
    turns[5] = Quat::from_rotation_x(-75.0_f32.to_radians());
    turns[6] = turns[5];
    let weights = garment.weigh_examples(|joint| turns[joint as usize]);
    for (example, weight) in garment.examples.iter().zip(weights) {
        let expected = match example {
            FoldExample {
                pose: FoldPose::Knee(60 | 90),
                side: Some(BodySide::Left),
            } => 0.5,
            FoldExample {
                pose: FoldPose::Rest,
                ..
            } => 1.0,
            _ => 0.0,
        };
        assert!((weight - expected).abs() < 1e-3, "{weight} of {example:?}");
    }
}
