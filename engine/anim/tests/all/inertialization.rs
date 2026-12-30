use std::f32::consts::PI;
use std::slice;

use plana_anim::components::{AnimationRagdollPoseRequest, Posture, RagdollLimbPose};
use plana_anim::inertialization::{
    Inertialization, ShownMotion, damp_spring, decay_spring, from_scaled_axis, to_scaled_axis,
};
use plana_anim::pose::JointTransform;
use plana_anim::runtime::SkinnedMeshRuntime;
use plana_core::math::{Quat, Vec3, WorldPosition};

use crate::stage::{MadeCharacter, Stage};
use crate::{TICK_SEC, assert_near, distance, skeleton};

const HALF_LIFE_SEC: f32 = 0.05;

fn angle_rad(a: Quat, b: Quat) -> f32 {
    to_scaled_axis(a * b.inverse()).length()
}
fn moved(x: f32, y: f32, z: f32) -> JointTransform {
    JointTransform {
        translation: Vec3::new(x, y, z),
        ..JointTransform::default()
    }
}
fn turned(angle_rad: f32) -> JointTransform {
    JointTransform {
        rotation: Quat::from_axis_angle(Vec3::X, angle_rad),
        ..JointTransform::default()
    }
}
/// The poses shown over a motion that goes through `destinations`, one a tick.
fn shown_over(
    state: &mut Inertialization,
    destinations: &[Vec<JointTransform>],
) -> Vec<Vec<JointTransform>> {
    let shown = destinations.iter().map(|destination| {
        let mut pose = destination.clone();
        state.apply(&mut pose, TICK_SEC);
        pose
    });
    shown.collect()
}
fn left_from(previous_pose: &[JointTransform], pose: &[JointTransform]) -> Inertialization {
    let mut state = Inertialization::default();
    let shown = ShownMotion {
        pose,
        previous_pose,
        delta_sec: TICK_SEC,
    };
    state.begin(shown, &[], HALF_LIFE_SEC);
    state
}

#[test]
fn a_spring_decays_steadily_whatever_the_step_is() {
    const HALF_LIFE_SEC: f32 = 0.1;
    let (mut offset, mut velocity) = (1.0_f32, 0.0);
    for _ in 0..60 {
        let previous = offset;
        decay_spring(&mut offset, &mut velocity, HALF_LIFE_SEC, TICK_SEC);
        assert!((-1e-6..=previous + 1e-6).contains(&offset));
    }
    assert_near(offset, 0.0, 1e-3);

    let start = (Vec3::X, Vec3::new(0.0, 0.0, 2.0));
    let (mut coarse, mut fine) = (start, start);
    decay_spring(&mut coarse.0, &mut coarse.1, HALF_LIFE_SEC, 0.5);
    for _ in 0..30 {
        decay_spring(&mut fine.0, &mut fine.1, HALF_LIFE_SEC, 0.5 / 30.0);
    }
    assert_near(distance(coarse.0, fine.0), 0.0, 1e-5);

    let (mut held, mut held_velocity) = (0.3_f32, 1.0);
    decay_spring(&mut held, &mut held_velocity, HALF_LIFE_SEC, 0.0);
    assert_eq!((held, held_velocity), (0.3, 1.0));

    let goal = Vec3::new(2.0, -1.0, 0.5);
    let (mut value, mut velocity) = (Vec3::ZERO, Vec3::ZERO);
    for _ in 0..120 {
        damp_spring(&mut value, &mut velocity, goal, HALF_LIFE_SEC, TICK_SEC);
    }
    assert_near(distance(value, goal), 0.0, 1e-3);
}

#[test]
fn a_rotation_goes_through_a_scaled_axis_the_short_way() {
    for rotation in [
        Quat::IDENTITY,
        Quat::from_axis_angle(Vec3::new(1.0, 2.0, 3.0).normalize(), 0.3),
        Quat::from_axis_angle(Vec3::Y, 3.0),
        Quat::from_axis_angle(Vec3::new(0.0, 0.0, 1.0), 1e-6),
    ] {
        let axis = to_scaled_axis(rotation);
        assert!(axis.length() <= PI + 1e-4);
        assert!(angle_rad(from_scaled_axis(axis), rotation) < 1e-4);
        assert!(distance(to_scaled_axis(-rotation), axis) < 1e-4);
    }
    let axis = to_scaled_axis(Quat::from_axis_angle(Vec3::new(0.0, 0.0, 1.0), 0.5));
    assert_near(axis.z, 0.5, 1e-5);
}

#[test]
fn a_new_motion_starts_from_the_shown_pose_and_settles() {
    let shown = [turned(0.4), moved(0.0, 1.0, 0.0)];
    let destination = vec![turned(-0.6), moved(0.0, 0.8, 0.1)];
    let mut state = left_from(&[], &shown);
    assert!(state.active);
    let mut paused = destination.clone();
    state.apply(&mut paused, 0.0);
    let poses = shown_over(&mut state, &vec![destination.clone(); 60]);
    for pose in [&paused, &poses[0]] {
        assert!(angle_rad(pose[0].rotation, shown[0].rotation) < 1e-5);
        assert!(distance(pose[1].translation, shown[1].translation) < 1e-6);
    }
    assert!(!state.active);
    assert_eq!(poses[59], destination);

    let mut of_another_skeleton = left_from(&[], &[JointTransform::default(); 3]);
    assert_eq!(
        shown_over(&mut of_another_skeleton, slice::from_ref(&destination))[0],
        destination
    );
    assert!(!of_another_skeleton.active);
}

/// How far the speed of a joint may change within one tick, as a share of the speed.
fn largest_kink(before: [f32; 2], shown: &[f32]) -> f32 {
    let path: Vec<f32> = before.into_iter().chain(shown.iter().copied()).collect();
    let speed = path[1] - path[0];
    let kinks = path.windows(3).map(|at| at[2] - 2.0 * at[1] + at[0]);
    kinks.map(|kink| (kink / speed).abs()).fold(0.0, f32::max)
}

#[test]
fn a_change_between_two_moving_poses_has_no_jerk() {
    let step_m = 0.03;
    for destination_steps in [2.0, 0.0, -1.0_f32] {
        let mut state = left_from(&[moved(0.0, 0.0, -step_m)], &[moved(0.0, 0.0, 0.0)]);
        let destinations: Vec<_> = (0..30)
            .map(|tick| {
                vec![moved(
                    0.0,
                    0.0,
                    0.05 + tick as f32 * destination_steps * step_m,
                )]
            })
            .collect();
        let shown = shown_over(&mut state, &destinations);
        let z: Vec<f32> = shown.iter().map(|pose| pose[0].translation.z).collect();
        assert_near(z[0], step_m, 5e-4);
        let kink = largest_kink([-step_m, 0.0], &z);
        let change = (destination_steps - 1.0).abs();
        assert!(kink < change * 0.75, "{destination_steps}: {kink}");
    }
}

#[test]
fn a_change_between_poses_almost_half_a_turn_apart_keeps_the_shown_speed() {
    let step_rad = 0.1;
    let mut state = left_from(&[turned(3.0 - step_rad)], &[turned(3.0)]);
    let shown = shown_over(&mut state, &vec![vec![turned(0.0)]; 2]);
    let mut previous = turned(3.0);
    for pose in shown {
        let step = to_scaled_axis(pose[0].rotation * previous.rotation.inverse());
        assert!(step.x > step_rad * 0.5 && step.x < step_rad * 1.1, "{step}");
        previous = pose[0];
    }
}

#[test]
fn a_change_while_an_older_one_fades_has_no_jerk() {
    let still = vec![JointTransform::default()];
    let mut state = left_from(&[], &[moved(0.0, 0.0, 0.3)]);
    let before = shown_over(&mut state, &vec![still.clone(); 5]);
    let mut state = left_from(&before[3], &before[4]);
    let after = shown_over(&mut state, &vec![still; 30]);
    let z = |pose: &Vec<JointTransform>| pose[0].translation.z;
    let after: Vec<f32> = after.iter().map(z).collect();
    assert!(largest_kink([z(&before[3]), z(&before[4])], &after) < 0.5);
}

#[test]
fn each_joint_may_fade_with_its_own_half_life() {
    let shown = [moved(0.1, 0.0, 0.0); 2];
    let left_after = |joint_half_life_sec: &[f32]| {
        let mut state = Inertialization::default();
        let shown = ShownMotion {
            pose: &shown,
            ..ShownMotion::default()
        };
        state.begin(shown, joint_half_life_sec, HALF_LIFE_SEC);
        let poses = shown_over(&mut state, &vec![vec![JointTransform::default(); 2]; 15]);
        poses[14]
            .iter()
            .map(|joint| joint.translation.x)
            .collect::<Vec<_>>()
    };
    let left = left_after(&[0.05, 0.25]);
    assert!(left[0] < 0.01);
    assert!(left[1] > 0.05);
    let one_for_two_joints = [0.25];
    assert!(left_after(&one_for_two_joints)[1] < 0.01);
}

#[test]
fn getting_up_from_a_ragdoll_that_lay_still_starts_without_a_false_velocity() {
    let mut stage = Stage::without_content();
    let rig = MadeCharacter {
        name: "faller",
        skeleton: skeleton(&[
            ("Hips", None, Vec3::new(0.0, 0.94, 0.0)),
            ("LeftThigh", Some(0), Vec3::ZERO),
        ]),
        avatar: None,
    };
    let faller = stage.spawn_made(&rig);
    let tick_in = |stage: &mut Stage, posture| {
        stage.steer(faller, |input| input.posture = posture);
        stage.ticks(1);
    };
    for _ in 0..3 {
        tick_in(&mut stage, Posture::Grounded);
    }
    let lying_thigh = RagdollLimbPose {
        joint: 1,
        position: WorldPosition::new(0.0, 0.94, 0.0),
        rotation: Quat::from_axis_angle(Vec3::X, PI / 2.0),
    };
    for _ in 0..10 {
        let target = stage.world.entities().make_ref(faller);
        stage.world.send_request(AnimationRagdollPoseRequest {
            target,
            limbs: vec![lying_thigh],
        });
        tick_in(&mut stage, Posture::Ragdoll);
    }
    let mut previous_deg = 90.0;
    for tick in 0..12 {
        tick_in(&mut stage, Posture::GetUpBack);
        let shown: &SkinnedMeshRuntime = stage.world.expect(faller);
        let shown_deg = angle_rad(shown.local_poses[1].rotation, Quat::IDENTITY).to_degrees();
        assert!(
            shown_deg <= previous_deg + 0.5,
            "tick {tick}: {shown_deg} from standing"
        );
        if tick == 0 {
            assert!(
                shown_deg > 45.0,
                "the ragdoll did not lay the thigh down: {shown_deg}"
            );
        }
        previous_deg = shown_deg;
    }
}
