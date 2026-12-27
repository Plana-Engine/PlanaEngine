//! Characters that look at something and hold their hands somewhere.

use plana_anim::components::{Animator, HandIk, LookAtIk};
use plana_anim::pose::{PoseEdit, bind_pose};
use plana_anim::two_bone_ik::{self, solve_look_at};
use plana_asset::humanoid::BoneId;
use plana_core::logging::capture;
use plana_core::math::{Quat, Vec3, WorldPosition, extract_rotation, yaw_forward, yaw_rad_of};
use plana_world::entity::EntityId;

use crate::stage::{BLEND_SPACE_GRAPH, Stage, VROID};
use crate::{assert_near, model_matrices, position, skeleton};

const TO_THE_LEFT: WorldPosition = WorldPosition::new(-2.5, 1.5, -2.0);

fn heroine() -> (Stage, EntityId) {
    let mut stage = Stage::new();
    let heroine = stage.spawn_with_graph("Heroine", VROID, BLEND_SPACE_GRAPH);
    let still_arms = Animator {
        upper_body_weight: 0.0,
        ..Animator::default()
    };
    stage.world.insert(heroine, still_arms);
    stage.ticks(20);
    (stage, heroine)
}

/// Where the head faces after a few ticks.
fn look_at(stage: &mut Stage, entity: EntityId, target: WorldPosition) -> Vec3 {
    let look = LookAtIk {
        target_world_position: target,
        weight: 1.0,
        ..LookAtIk::default()
    };
    stage.world.insert(entity, look);
    stage.ticks(4);
    let head = extract_rotation(&stage.bone_matrix(entity, BoneId::Head));
    let t_pose = stage
        .avatar(entity)
        .bone(BoneId::Head)
        .t_pose_model_rotation;
    head * t_pose.inverse() * Vec3::FORWARD
}

#[test]
fn a_head_turns_to_its_target_and_not_to_one_behind_it() {
    let (mut stage, heroine) = heroine();
    assert!(look_at(&mut stage, heroine, TO_THE_LEFT).x < -0.15);
    let to_the_right = WorldPosition::new(3.5, 1.5, -2.0);
    assert!(look_at(&mut stage, heroine, to_the_right).x > 0.15);
    let behind = WorldPosition::new(0.4, 1.5, 5.0);
    assert!(look_at(&mut stage, heroine, behind).z < 0.35);
}

#[test]
fn a_target_that_is_no_number_shows_the_rest_pose_and_is_reported_once() {
    let (mut stage, heroine) = heroine();
    look_at(&mut stage, heroine, TO_THE_LEFT);
    let nowhere = WorldPosition::new(f64::NAN, 1.5, -2.0);
    let (_, logs) = capture(|| look_at(&mut stage, heroine, nowhere));
    let reports = logs.iter().filter(|(_, text)| text.contains("rest pose"));
    assert_eq!(reports.count(), 1, "{logs:?}");
    for matrix in stage.model_matrices(heroine) {
        assert!(matrix.0.iter().all(|column| column.xyz().is_finite()));
    }
    assert!(look_at(&mut stage, heroine, TO_THE_LEFT).x < -0.15);
}

#[test]
fn a_head_that_faces_its_target_already_does_not_turn_further() {
    let yaw_rad = 25_f32.to_radians();
    let head = skeleton(&[("Head", None, Vec3::new(0.0, 1.5, 0.0))]);
    let mut pose = bind_pose(&head);
    pose[0].rotation = Quat::from_axis_angle(Vec3::UP, yaw_rad);
    let mut model = model_matrices(&head, &pose);
    let ik = two_bone_ik::LookAtIk {
        upper_chest: None,
        neck: None,
        head: 0,
        eyes: [None, None],
        target: position(&model, 0) + yaw_forward(yaw_rad) * 2.0,
        weight: 1.0,
        max_yaw_rad: 1.3,
        max_pitch_rad: 0.8,
        head_t_pose_rotation: None,
    };
    solve_look_at(&ik, &mut PoseEdit::new(&head, &mut pose, &mut model));
    assert_near(yaw_rad_of(pose[0].rotation * Vec3::FORWARD), yaw_rad, 1e-3);
}

#[test]
fn hands_go_where_they_are_held() {
    let (mut stage, heroine) = heroine();
    let mut hold = |height_m: f32| {
        let hands = HandIk {
            left_target_model_m: Vec3::new(-0.18, height_m, -0.42),
            right_target_model_m: Vec3::new(0.18, height_m, -0.42),
            weight: 1.0,
            ..HandIk::default()
        };
        stage.world.insert(heroine, hands);
        stage.ticks(4);
        [BoneId::LeftHand, BoneId::RightHand].map(|hand| stage.bone_position(heroine, hand).y)
    };
    let (low, high) = (hold(1.02), hold(1.22));
    assert!(high[0] - low[0] > 0.1 && high[1] - low[1] > 0.1);
}
