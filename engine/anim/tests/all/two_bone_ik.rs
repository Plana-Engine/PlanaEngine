use plana_anim::pose::{PoseEdit, bind_pose};
use plana_anim::two_bone_ik::{Bend, EndGoal, TwoBoneIk, solve_two_bone_ik};
use plana_asset::skeleton::Skeleton;
use plana_core::math::{Mat4, Quat, Vec3};

use crate::{distance, model_matrices, position, skeleton};

fn leg() -> Skeleton {
    skeleton(&[
        ("Thigh", None, Vec3::new(0.0, 1.0, 0.0)),
        ("Calf", Some(0), Vec3::new(0.0, -0.45, 0.0)),
        ("Foot", Some(1), Vec3::new(0.0, -0.45, 0.0)),
    ])
}

/// The rotation of the thigh, and the matrices after the leg reached the target.
fn reach(thigh: Quat, calf: Quat, target: Vec3, bend: Bend) -> (Quat, Vec<Mat4>) {
    let leg = leg();
    let mut pose = bind_pose(&leg);
    pose[0].rotation = thigh;
    pose[1].rotation = calf;
    let mut model = model_matrices(&leg, &pose);
    let ik = TwoBoneIk {
        root: 0,
        mid: 1,
        end: 2,
        target,
        bend,
        end_goal: EndGoal::Follow,
        weight: 1.0,
    };
    solve_two_bone_ik(&ik, &mut PoseEdit::new(&leg, &mut pose, &mut model));
    assert!(distance(position(&model, 2), target) < 2e-3);
    (pose[0].rotation, model)
}

#[test]
fn a_bent_leg_reaches_its_target_with_the_knee_on_the_side_of_the_pole() {
    let thigh = Quat::from_axis_angle(Vec3::X, 0.5);
    let calf = Quat::from_axis_angle(Vec3::X, -0.9);
    let target = Vec3::new(-0.05, 0.35, -0.14);
    let (_, model) = reach(thigh, calf, target, Bend::Toward(Vec3::NEG_Z));
    assert!(position(&model, 1).z < -0.05);
    let (_, model) = reach(thigh, calf, target, Bend::Toward(Vec3::X));
    assert!(position(&model, 1).x > 0.05);
}

#[test]
fn a_leg_passing_through_straight_does_not_flip_its_thigh() {
    let mut previous: Option<Quat> = None;
    for step in -20..=20_i16 {
        // The animated knee goes from bent a little sideways, through straight, to the other side.
        let knee_rad = 0.005 * f32::from(step);
        let (thigh, _) = reach(
            Quat::from_axis_angle(Vec3::NEG_Z, -knee_rad * 0.5),
            Quat::from_axis_angle(Vec3::NEG_Z, knee_rad),
            Vec3::new(0.0, 0.101, 0.0),
            Bend::Toward(Vec3::NEG_Z),
        );
        if let Some(previous) = previous {
            let cosine = previous.dot(thigh).abs();
            assert!(cosine > 10_f32.to_radians().cos(), "knee {knee_rad} rad");
        }
        previous = Some(thigh);
    }
}

#[test]
fn moving_the_foot_of_a_turned_out_leg_leaves_its_knee_turned_out() {
    let turned_out = Quat::from_axis_angle(Vec3::Y, (-40_f32).to_radians());
    for knee_rad in [0.0, 0.05, 0.6] {
        let (_, model) = reach(
            turned_out * Quat::from_axis_angle(Vec3::X, knee_rad * 0.5),
            Quat::from_axis_angle(Vec3::X, -knee_rad),
            Vec3::new(0.0, 0.25, 0.0),
            Bend::AsPosed,
        );
        let knee = position(&model, 1);
        let heading = Vec3::new(knee.x, 0.0, knee.z).normalize();
        let expected = turned_out * Vec3::NEG_Z;
        assert!(heading.dot(expected) > 0.999, "knee {knee_rad} rad");
    }
}

#[test]
fn a_nearly_straight_leg_keeps_its_knee_ahead_when_the_foot_is_lifted() {
    for step in -20..=20_i16 {
        // The animated knee points a little to the side and up to 5 cm backward.
        let backward_rad = 0.006 * f32::from(step);
        let bend = Vec3::new(backward_rad, 0.0, 0.03).length();
        let axis = Vec3::new(backward_rad, 0.0, 0.03) / bend;
        let (_, model) = reach(
            Quat::from_axis_angle(axis, -bend * 0.5),
            Quat::from_axis_angle(axis, bend),
            Vec3::new(0.0, 0.25, 0.0),
            Bend::AsPosed,
        );
        assert!(position(&model, 1).z < -0.1, "knee {backward_rad} rad");
    }
}
