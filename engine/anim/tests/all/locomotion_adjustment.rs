use plana_anim::locomotion_adjustment::{
    CrouchSettings, LandingSettings, LeanSettings, LocomotionAdjustmentState, LocomotionFrame,
    LocomotionMotion, StrideWarpingSettings,
};
use plana_anim::pose::{JointTransform, PoseEdit, bind_pose};
use plana_asset::skeleton::Joint;
use plana_core::math::{Mat4, Quat, Vec2, Vec3, WorldPosition};

use crate::{
    CHEST, HIPS, LEFT_FOOT, LEFT_THIGH, RIGHT_FOOT, RIGHT_THIGH, TICK_SEC, assert_near, distance,
    leg_joints, leg_skeleton, model_matrices, position,
};

fn frame() -> LocomotionFrame {
    LocomotionFrame {
        delta_sec: TICK_SEC,
        ..LocomotionFrame::default()
    }
}

#[test]
fn a_landing_sinks_the_hips_with_the_feet_planted_and_recovers() {
    let settings = LandingSettings::default();
    let skeleton = leg_skeleton();
    let deepest_drop_m = |fall_speed_mps: f32, level_speed_mps: f32| {
        let mut state = LocomotionAdjustmentState::default();
        let mut deepest_m = 0.0_f32;
        for tick in 0..120 {
            let grounded = tick >= 5;
            let mut pose = bind_pose(&skeleton);
            let mut model = model_matrices(&skeleton, &pose);
            let (hips, foot) = (position(&model, HIPS), position(&model, LEFT_FOOT));
            let fall_mps = if grounded { 0.0 } else { -fall_speed_mps };
            state.absorb_landing(
                &settings,
                &LocomotionFrame {
                    grounded,
                    ..frame()
                },
                Vec3::new(0.0, fall_mps, -level_speed_mps),
                &leg_joints(),
                &mut PoseEdit::new(&skeleton, &mut pose, &mut model),
            );
            let drop_m = hips.y - position(&model, HIPS).y;
            deepest_m = deepest_m.max(drop_m);
            assert!(distance(position(&model, LEFT_FOOT), foot) < 2e-3);
            if !grounded || tick == 119 {
                assert_near(drop_m, 0.0, 1e-3);
            }
        }
        deepest_m
    };
    let standing_m = deepest_drop_m(4.0, 0.0);
    assert!(standing_m > 0.08);
    let running_m = standing_m * settings.running_scale;
    assert_near(deepest_drop_m(4.0, 4.0), running_m, 0.005);
    assert_near(deepest_drop_m(9.0, 4.0), deepest_drop_m(9.0, 0.0), 0.005);
    assert!(deepest_drop_m(40.0, 0.0) <= settings.max_drop_m + 1e-3);
    assert!(deepest_drop_m(0.0, 0.0) < 1e-3);
}

#[test]
fn a_jump_right_after_a_landing_does_not_raise_the_hips_at_once() {
    let settings = LandingSettings::default();
    let skeleton = leg_skeleton();
    let mut state = LocomotionAdjustmentState::default();
    let mut drops_m = Vec::new();
    for tick in 0..20 {
        let grounded = (5..11).contains(&tick);
        let mut pose = bind_pose(&skeleton);
        let mut model = model_matrices(&skeleton, &pose);
        let hips = position(&model, HIPS);
        let fall_mps = if tick < 5 { -4.0 } else { 0.0 };
        state.absorb_landing(
            &settings,
            &LocomotionFrame {
                grounded,
                ..frame()
            },
            Vec3::new(0.0, fall_mps, 0.0),
            &leg_joints(),
            &mut PoseEdit::new(&skeleton, &mut pose, &mut model),
        );
        drops_m.push(hips.y - position(&model, HIPS).y);
    }
    assert!(drops_m[10] > 0.08);
    let risen_m = drops_m[10..].windows(2).map(|drop| drop[0] - drop[1]);
    assert!(risen_m.fold(0.0, f32::max) < 0.02);
}

fn angle_from_up_rad(matrix: &Mat4) -> f32 {
    matrix
        .y_axis
        .truncate()
        .normalize()
        .y
        .clamp(-1.0, 1.0)
        .acos()
}

/// The state and the matrices after a while of the same motion.
fn lean_for(
    ticks: u32,
    settings: &LeanSettings,
    motion: LocomotionMotion,
) -> (LocomotionAdjustmentState, Vec<Mat4>) {
    let skeleton = leg_skeleton();
    let mut state = LocomotionAdjustmentState::default();
    let mut pose = Vec::new();
    for _ in 0..ticks {
        pose = bind_pose(&skeleton);
        state.lean(
            settings,
            &frame(),
            &motion,
            &leg_joints(),
            &skeleton,
            &mut pose,
        );
    }
    (state, model_matrices(&skeleton, &pose))
}

#[test]
fn the_chest_tilts_into_the_acceleration_and_stays_within_the_limit() {
    let settings = LeanSettings {
        body_fraction: 0.0,
        ..LeanSettings::default()
    };
    let skeleton = leg_skeleton();
    let mut state = LocomotionAdjustmentState::default();
    let mut pose = Vec::new();
    for tick in 0..90 {
        let time_sec = f64::from(tick) * f64::from(TICK_SEC);
        let frame = LocomotionFrame {
            entity_position: WorldPosition::new(0.5 * 20.0 * time_sec * time_sec, 0.0, 0.0),
            ..frame()
        };
        let motion = state.track_motion(&frame);
        pose = bind_pose(&skeleton);
        state.lean(
            &settings,
            &frame,
            &motion,
            &leg_joints(),
            &skeleton,
            &mut pose,
        );
    }
    let model = model_matrices(&skeleton, &pose);
    let chest = &model[CHEST as usize];
    assert!(chest.y_axis.x > 0.05);
    let lean_deg = angle_from_up_rad(chest).to_degrees();
    assert!((settings.max_lean_deg * 0.8..=settings.max_lean_deg + 0.1).contains(&lean_deg));
    assert!(distance(position(&model, LEFT_FOOT), Vec3::new(-0.1, 0.1, 0.0)) < 1e-4);
}

#[test]
fn the_whole_body_tilts_into_a_turn_about_the_floor_under_the_hips() {
    let settings = LeanSettings::default();
    let motion = LocomotionMotion {
        velocity_mps: Vec3::new(0.0, 0.0, -3.0),
        acceleration_mps2: Vec3::new(3.0, 0.0, 0.0),
    };
    let (state, model) = lean_for(120, &settings, motion);
    let lean_rad = state.lean_rad.x;
    assert!(lean_rad > 0.05);
    let body_rad = lean_rad * settings.body_fraction;
    let hips = position(&model, HIPS);
    assert_near(hips.x, 0.95 * body_rad.sin(), 1e-4);
    assert_near(hips.y, 0.95 * body_rad.cos(), 1e-4);
    assert_near(angle_from_up_rad(&model[HIPS as usize]), body_rad, 1e-4);
    assert_near(angle_from_up_rad(&model[CHEST as usize]), lean_rad, 1e-3);
}

#[test]
fn the_chest_tips_toward_the_hill_it_climbs_but_not_on_the_way_down() {
    let settings = LeanSettings::default();
    let forward_lean_deg = |rise_mps: f32| {
        let motion = LocomotionMotion {
            velocity_mps: Vec3::new(0.0, rise_mps, -4.0),
            acceleration_mps2: Vec3::ZERO,
        };
        lean_for(120, &settings, motion).0.lean_rad.y.to_degrees()
    };
    let rise_mps = 4.0 * 20_f32.to_radians().tan();
    assert_near(
        forward_lean_deg(rise_mps),
        20.0 * settings.uphill_fraction,
        0.2,
    );
    assert_near(forward_lean_deg(0.0), 0.0, 0.01);
    assert_near(forward_lean_deg(-rise_mps), 0.0, 0.01);
}

/// The left foot ahead of the hips and the right one behind.
fn stride_pose() -> Vec<JointTransform> {
    let mut pose = bind_pose(&leg_skeleton());
    pose[LEFT_THIGH as usize].rotation = Quat::from_axis_angle(Vec3::X, 0.18);
    pose[RIGHT_THIGH as usize].rotation = Quat::from_axis_angle(Vec3::X, -0.18);
    pose
}

/// The matrices of the stride pose, warped from a clip that walks forward at 2 m/s.
fn warp(state: &mut LocomotionAdjustmentState, delta_sec: f32, velocity_mps: Vec3) -> Vec<Mat4> {
    let frame = LocomotionFrame {
        delta_sec,
        ..frame()
    };
    warp_in(state, &frame, velocity_mps, Vec2::NEG_Y)
}

fn warp_in(
    state: &mut LocomotionAdjustmentState,
    frame: &LocomotionFrame,
    velocity_mps: Vec3,
    way: Vec2,
) -> Vec<Mat4> {
    let skeleton = leg_skeleton();
    let mut pose = stride_pose();
    let mut model = model_matrices(&skeleton, &pose);
    state.warp_stride(
        &StrideWarpingSettings::default(),
        frame,
        velocity_mps,
        way,
        2.0,
        &leg_joints(),
        &mut PoseEdit::new(&skeleton, &mut pose, &mut model),
    );
    model
}

#[test]
fn stride_warping_lengthens_the_stride_along_the_way() {
    let before = model_matrices(&leg_skeleton(), &stride_pose());
    let hips_z = position(&before, HIPS).z;
    assert!(position(&before, LEFT_FOOT).z < hips_z - 0.05);
    assert!(position(&before, RIGHT_FOOT).z > hips_z + 0.05);

    let mut state = LocomotionAdjustmentState::default();
    let after = warp(&mut state, 1.0, Vec3::new(0.0, 0.0, -2.4));
    assert_near(state.stride_ratio, 1.2, 0.002);
    for foot in [LEFT_FOOT, RIGHT_FOOT] {
        let (before, after) = (position(&before, foot), position(&after, foot));
        assert_near(after.z - hips_z, (before.z - hips_z) * 1.2, 5e-3);
        assert_near(after.x, before.x, 5e-3);
    }

    let max_ratio = StrideWarpingSettings::default().max_stride_ratio;
    warp(&mut state, 1.0, Vec3::new(0.0, 0.0, -10.0));
    assert_near(state.stride_ratio, max_ratio, 0.002);
    warp(&mut state, TICK_SEC, Vec3::new(0.0, 0.0, -0.1));
    assert!(state.stride_ratio > 1.3 && state.stride_ratio < max_ratio);
}

#[test]
fn stride_warping_points_forward_steps_along_a_sideways_way() {
    let before = model_matrices(&leg_skeleton(), &stride_pose());
    let hips_z = position(&before, HIPS).z;
    let mut state = LocomotionAdjustmentState::default();
    let after = warp(&mut state, TICK_SEC, Vec3::new(-2.0, 0.0, 0.0));
    for foot in [LEFT_FOOT, RIGHT_FOOT] {
        let (before, after) = (position(&before, foot), position(&after, foot));
        assert_near(after.x - before.x, before.z - hips_z, 5e-3);
        assert_near(after.z, hips_z, 5e-3);
    }
}

#[test]
fn the_steps_of_a_recorded_clip_turn_to_the_way_of_the_character() {
    let way_off_rad = 30.0_f32.to_radians();
    let frame = LocomotionFrame {
        recorded_stride_scale: Some(1.0),
        way_off_rad,
        ..frame()
    };
    let before = model_matrices(&leg_skeleton(), &stride_pose());
    let hips_z = position(&before, HIPS).z;
    let way = Quat::from_axis_angle(Vec3::Y, way_off_rad) * Vec3::NEG_Z;
    let warp = |state: &mut _| warp_in(state, &frame, way * 2.0, Vec2::new(way.x, way.z));
    let mut state = LocomotionAdjustmentState::default();
    let first = warp(&mut state);
    assert!(
        position(&first, LEFT_FOOT).distance(position(&before, LEFT_FOOT)) < 0.01,
        "the turn starts softly"
    );
    let mut after = first;
    for _ in 0..60 {
        after = warp(&mut state);
    }
    assert_near(state.stride_turn_rad, way_off_rad, 0.01);
    for foot in [LEFT_FOOT, RIGHT_FOOT] {
        let (before, after) = (position(&before, foot), position(&after, foot));
        let along_m = before.z - hips_z;
        assert_near(after.x - before.x, along_m * way_off_rad.sin(), 5e-3);
        assert_near(after.z - hips_z, along_m * way_off_rad.cos(), 5e-3);
    }
}

#[test]
fn crouching_sinks_the_hips_over_planted_feet_and_stands_back_up() {
    let settings = CrouchSettings::default();
    let skeleton = leg_skeleton();
    let standing = model_matrices(&skeleton, &bind_pose(&skeleton));
    let (hips_m, foot) = (position(&standing, HIPS).y, position(&standing, LEFT_FOOT));
    let mut state = LocomotionAdjustmentState::default();
    let hips_after = |state: &mut LocomotionAdjustmentState, crouching: bool, ticks: u32| {
        let mut model = Vec::new();
        for _ in 0..ticks {
            let mut pose = bind_pose(&skeleton);
            model = model_matrices(&skeleton, &pose);
            state.crouch(
                &settings,
                &LocomotionFrame {
                    crouching,
                    ..frame()
                },
                &leg_joints(),
                &mut PoseEdit::new(&skeleton, &mut pose, &mut model),
            );
            assert!(distance(position(&model, LEFT_FOOT), foot) < 0.01);
        }
        position(&model, HIPS).y
    };
    let crouched_m = hips_m - settings.hips_drop_m;
    assert_near(hips_after(&mut state, true, 60), crouched_m, 0.01);
    state.pelvis_offset_m = -0.1;
    assert_near(hips_after(&mut state, true, 1), crouched_m + 0.1, 0.01);
    state.pelvis_offset_m = 0.0;
    assert_near(hips_after(&mut state, false, 60), hips_m, 0.01);
}

#[test]
fn crouching_keeps_the_arms_hanging_whether_or_not_the_head_is_held_up() {
    let mut skeleton = leg_skeleton();
    let arm = skeleton.joints.len();
    skeleton.joints.push(Joint {
        parent: Some(CHEST),
        ..Joint::default()
    });
    let mut joints = leg_joints();
    joints.upper_arms[0] = Some(arm as u32);
    let arm_rotation = |head_up_fraction: f32| {
        let mut pose = bind_pose(&skeleton);
        let mut model = model_matrices(&skeleton, &pose);
        LocomotionAdjustmentState::default().crouch(
            &CrouchSettings {
                head_up_fraction,
                ..CrouchSettings::default()
            },
            &LocomotionFrame {
                delta_sec: 1.0,
                crouching: true,
                ..frame()
            },
            &joints,
            &mut PoseEdit::new(&skeleton, &mut pose, &mut model),
        );
        pose[arm].rotation
    };
    let head_up = arm_rotation(0.75);
    assert_ne!(head_up, Quat::IDENTITY);
    assert_eq!(arm_rotation(0.0), head_up);
}
