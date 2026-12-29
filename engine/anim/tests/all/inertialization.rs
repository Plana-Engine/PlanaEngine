use std::f32::consts::PI;

use plana_anim::components::{AnimationRagdollPoseRequest, Posture, RagdollLimbPose};
use plana_anim::inertialization::{
    Inertialization, PoseChange, damp_spring, decay_spring, from_scaled_axis, to_scaled_axis,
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
fn shown_on(state: &Inertialization, destination: &[JointTransform]) -> Vec<JointTransform> {
    let mut pose = destination.to_vec();
    state.apply(&mut pose);
    pose
}
fn begun(change: PoseChange) -> Inertialization {
    let mut state = Inertialization::default();
    state.begin(PoseChange {
        delta_sec: TICK_SEC,
        ..change
    });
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
fn a_new_pose_starts_from_the_shown_one_and_settles() {
    let previous = [turned(0.38), moved(0.0, 0.99, 0.0)];
    let shown = [turned(0.40), moved(0.0, 1.0, 0.0)];
    let destination = [turned(-0.6), moved(0.0, 0.8, 0.1)];
    let change = PoseChange {
        shown: &shown,
        previously_shown: &previous,
        destination: &destination,
        ..PoseChange::default()
    };
    let mut state = begun(change);
    assert!(state.active);
    let first = shown_on(&state, &destination);
    assert!(angle_rad(first[0].rotation, shown[0].rotation) < 1e-5);
    assert!(distance(first[1].translation, shown[1].translation) < 1e-6);

    state.step(&[], HALF_LIFE_SEC, TICK_SEC);
    let second = shown_on(&state, &destination);
    assert!(second[1].translation.y > shown[1].translation.y - 0.05);
    assert!(angle_rad(second[0].rotation, shown[0].rotation) < 0.15);

    for _ in 0..60 {
        state.step(&[], HALF_LIFE_SEC, TICK_SEC);
    }
    assert!(!state.active);
    assert_eq!(shown_on(&state, &destination), destination);

    let mut state = begun(change);
    state.step(&[], HALF_LIFE_SEC, TICK_SEC * 3.0);
    let half_way = shown_on(&state, &destination);
    let restarted = begun(PoseChange {
        shown: &half_way,
        destination: &previous,
        ..PoseChange::default()
    });
    let again = shown_on(&restarted, &previous);
    assert!(angle_rad(again[0].rotation, half_way[0].rotation) < 1e-5);

    let of_another_skeleton = [JointTransform::default(); 3];
    let mismatched = begun(PoseChange {
        destination: &of_another_skeleton,
        ..change
    });
    assert!(!mismatched.active);
}

#[test]
fn a_change_between_two_moving_poses_keeps_the_shown_speed() {
    let step_m = 0.6 * TICK_SEC;
    let at = |steps: f32| [moved(0.0, 0.0, steps * step_m)];
    let steps_m = |previous_destination: &[JointTransform]| {
        let mut state = begun(PoseChange {
            shown: &at(0.0),
            previously_shown: &at(-1.0),
            destination: &at(1.0),
            previous_destination,
            ..PoseChange::default()
        });
        let mut shown_z = |destination: f32| {
            state.step(&[], HALF_LIFE_SEC, TICK_SEC);
            shown_on(&state, &at(destination))[0].translation.z
        };
        let (first, second) = (shown_z(1.0), shown_z(2.0));
        [first, second - first]
    };
    for step in steps_m(&at(0.0)) {
        assert_near(step, step_m, step_m * 0.01);
    }
    assert!(steps_m(&[])[1] > step_m * 1.25);
}

#[test]
fn a_change_while_an_older_one_fades_keeps_the_shown_speed() {
    let still = [JointTransform::default()];
    let mut state = begun(PoseChange {
        shown: &[moved(0.0, 0.0, 0.3)],
        destination: &still,
        ..PoseChange::default()
    });
    let next_z = |state: &mut Inertialization| {
        state.step(&[], HALF_LIFE_SEC, TICK_SEC);
        shown_on(state, &still)[0].translation.z
    };
    let before = [0, 1, 2, 3].map(|_| next_z(&mut state));
    let step_m = before[3] - before[2];
    let shown = shown_on(&state, &still);
    state.begin(PoseChange {
        shown: &shown,
        previously_shown: &shown,
        destination: &still,
        previous_destination: &still,
        delta_sec: TICK_SEC,
        adds_last_fade: true,
    });
    assert_near(next_z(&mut state) - before[3], step_m, step_m.abs() * 0.25);
}

#[test]
fn each_joint_may_fade_with_its_own_half_life() {
    let shown = [moved(0.1, 0.0, 0.0); 2];
    let destination = [JointTransform::default(); 2];
    let left_after = |joint_half_life_sec: &[f32]| {
        let mut state = begun(PoseChange {
            shown: &shown,
            destination: &destination,
            ..PoseChange::default()
        });
        for _ in 0..15 {
            state.step(joint_half_life_sec, HALF_LIFE_SEC, TICK_SEC);
        }
        shown_on(&state, &destination)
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
