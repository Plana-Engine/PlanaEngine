use plana_anim::locomotion_adjustment::{
    FootLockSettings, FootPhase, LocomotionAdjustmentState, LocomotionFrame, LocomotionJoints,
};
use plana_anim::pose::{JointTransform, PoseEdit, bind_pose};
use plana_asset::skeleton::{Joint, Skeleton};
use plana_core::math::{Mat4, Quat, Vec3, WorldPosition};

use crate::{
    HIPS, LEFT_FOOT, LEFT_THIGH, LEFT_TOES, RIGHT_FOOT, RIGHT_THIGH, TICK_SEC, assert_near,
    distance, leg_joints, leg_skeleton, model_matrices, position,
};

const HIPS_AT: usize = HIPS as usize;
const LEFT_THIGH_AT: usize = LEFT_THIGH as usize;
const LEFT_FOOT_AT: usize = LEFT_FOOT as usize;
const RIGHT_THIGH_AT: usize = RIGHT_THIGH as usize;
const RIGHT_FOOT_AT: usize = RIGHT_FOOT as usize;

struct Walker {
    skeleton: Skeleton,
    joints: LocomotionJoints,
    settings: FootLockSettings,
    state: LocomotionAdjustmentState,
}

impl Walker {
    fn new(settings: FootLockSettings) -> Self {
        Self {
            skeleton: leg_skeleton(),
            joints: leg_joints(),
            settings,
            state: LocomotionAdjustmentState::default(),
        }
    }

    fn with_toes(settings: FootLockSettings) -> Self {
        let mut walker = Self::new(settings);
        for (side, foot) in [LEFT_FOOT, RIGHT_FOOT].into_iter().enumerate() {
            walker.joints.legs[side].as_mut().unwrap().toes =
                Some(walker.skeleton.joints.len() as u32);
            walker.skeleton.joints.push(Joint {
                parent: Some(foot),
                bind_translation: Vec3::new(0.0, -0.07, -0.13),
                ..Joint::default()
            });
        }
        walker
    }

    fn standing(mut self) -> Self {
        self.state.last_velocity_mps = Some(Vec3::ZERO);
        self
    }

    fn bind_pose(&self) -> Vec<JointTransform> {
        bind_pose(&self.skeleton)
    }

    /// The model matrices after the feet were locked.
    fn tick(&mut self, mut pose: Vec<JointTransform>, frame: &LocomotionFrame) -> Vec<Mat4> {
        let mut model = model_matrices(&self.skeleton, &pose);
        let mut edit = PoseEdit::new(&self.skeleton, &mut pose, &mut model);
        self.state
            .lock_feet(&self.settings, frame, &self.joints, &mut edit);
        model
    }

    fn is_locked(&self, side: usize) -> bool {
        self.state.feet[side].is_locked()
    }
    fn is_settling(&self, side: usize) -> bool {
        self.state.feet[side].phase == FootPhase::Settling
    }
}

fn frame() -> LocomotionFrame {
    LocomotionFrame {
        delta_sec: TICK_SEC,
        ..LocomotionFrame::default()
    }
}

fn frame_at_z(z: f32) -> LocomotionFrame {
    LocomotionFrame {
        entity_position: WorldPosition::new(0.0, 0.0, f64::from(z)),
        ..frame()
    }
}

fn no_settling() -> FootLockSettings {
    FootLockSettings {
        settle_step_distance_m: 0.0,
        ..FootLockSettings::default()
    }
}

fn level_distance(a: Vec3, b: Vec3) -> f32 {
    (a.x - b.x).hypot(a.z - b.z)
}

#[test]
fn a_sliding_planted_foot_is_pinned_and_springs_back_after_lift_off() {
    let mut walker = Walker::new(FootLockSettings::default());
    let mut locked_z = 0.0;
    for tick in 0..20_u8 {
        let time_sec = f32::from(tick) * TICK_SEC;
        let mut pose = walker.bind_pose();
        pose[HIPS_AT].translation.z = 0.9 * time_sec - 0.15;
        let model = walker.tick(pose, &frame_at_z(-time_sec));
        let foot_z = position(&model, LEFT_FOOT).z - time_sec;
        if tick >= 1 {
            assert!(walker.is_locked(0));
        }
        if tick == 1 {
            locked_z = foot_z;
        } else if tick > 1 {
            assert_near(foot_z, locked_z, 2e-3);
        }
    }

    let lift_time_sec = 20.0 * TICK_SEC;
    let mut gap_after_release_m = 0.0;
    for tick in 0..40 {
        let mut pose = walker.bind_pose();
        pose[HIPS_AT].translation.y += 0.2;
        pose[HIPS_AT].translation.z = 0.9 * lift_time_sec - 0.15;
        let clip_foot = position(&model_matrices(&walker.skeleton, &pose), LEFT_FOOT);
        let model = walker.tick(pose, &frame_at_z(-lift_time_sec));
        assert!(!walker.is_locked(0));
        if tick == 0 {
            gap_after_release_m = distance(position(&model, LEFT_FOOT), clip_foot);
            assert!(gap_after_release_m > 0.01);
        }
    }
    let left_m = walker.state.feet[0].release_offset_m.length();
    assert!(left_m < gap_after_release_m * 0.01);
}

#[test]
fn a_foot_in_the_air_is_not_locked() {
    let mut walker = Walker::new(FootLockSettings::default());
    for _ in 0..5 {
        let airborne = LocomotionFrame {
            grounded: false,
            ..frame()
        };
        walker.tick(walker.bind_pose(), &airborne);
    }
    assert!(!walker.is_locked(0));
}

#[test]
fn a_foot_that_stands_in_the_clip_stays_put_while_a_clip_change_moves_it_fast() {
    for stands in [true, false] {
        let mut walker = Walker::new(FootLockSettings::default());
        for tick in 0..10_u8 {
            let mut pose = walker.bind_pose();
            pose[HIPS_AT].translation.z = 3.0 * f32::from(tick.saturating_sub(6)) * TICK_SEC;
            let frame = LocomotionFrame {
                clip_contacts: [stands, false],
                ..frame()
            };
            walker.tick(pose, &frame);
        }
        assert_eq!(walker.is_locked(0), stands);
        assert!(!walker.is_locked(1));
    }
}

#[test]
fn a_foot_that_just_landed_keeps_a_minimum_stance_across_a_jump_of_the_pose() {
    let pinned_ticks = |jumped: bool| {
        let mut walker = Walker::new(FootLockSettings::default());
        let (mut pinned, mut drift_m, mut pinned_foot) = (0, 0.0_f32, Vec3::ZERO);
        for tick in 0..20_u8 {
            let lifted = tick >= 2;
            let mut pose = walker.bind_pose();
            if lifted {
                pose[HIPS_AT].translation.y += 0.2;
                pose[HIPS_AT].translation.z -= 0.02 * f32::from(tick - 1);
            }
            let frame = LocomotionFrame {
                pose_jump_count: u32::from(jumped && lifted),
                ..frame()
            };
            let model = walker.tick(pose, &frame);
            let foot = position(&model, LEFT_FOOT);
            if tick == 1 {
                assert!(walker.is_locked(0));
                pinned_foot = foot;
            } else if lifted && walker.is_locked(0) {
                pinned += 1;
                drift_m = drift_m.max(level_distance(foot, pinned_foot));
            }
        }
        (pinned, drift_m)
    };
    assert_eq!(pinned_ticks(false).0, 0);
    let (pinned, drift_m) = pinned_ticks(true);
    assert!((4..=6).contains(&pinned), "{pinned}");
    assert!(drift_m < 2e-3);
}

#[test]
fn a_long_planted_foot_holds_across_a_jump_of_the_pose_only_while_the_other_foot_stands() {
    let pinned_ticks = |jumped: bool, right_swinging: bool| {
        let mut walker = Walker::new(FootLockSettings::default());
        let mut pinned = 0;
        for tick in 0..40_u8 {
            let lifted = tick >= 20;
            let mut pose = walker.bind_pose();
            if lifted {
                pose[LEFT_THIGH_AT].translation.y += 0.2;
                pose[LEFT_THIGH_AT].translation.z -= 0.005 * f32::from(tick - 19);
            }
            if right_swinging && tick >= 15 {
                pose[RIGHT_THIGH_AT].translation.y += 0.2;
            }
            let frame = LocomotionFrame {
                pose_jump_count: u32::from(jumped && lifted),
                ..frame()
            };
            walker.tick(pose, &frame);
            if tick == 19 {
                assert!(walker.is_locked(0));
                assert_ne!(walker.is_locked(1), right_swinging);
            } else if lifted && walker.is_locked(0) {
                pinned += 1;
            }
        }
        pinned
    };
    assert_eq!(pinned_ticks(false, false), 0);
    assert!((4..=7).contains(&pinned_ticks(true, false)));
    assert_eq!(pinned_ticks(true, true), 0);
}

#[test]
fn a_released_foot_speeds_up_into_the_swing_instead_of_jumping_to_its_speed() {
    let mut walker = Walker::new(FootLockSettings {
        swing_clearance_m: 0.0,
        ..FootLockSettings::default()
    });
    let swing_step_m = 3.0 * TICK_SEC;
    let mut foot_z = Vec::new();
    for tick in 0..14_u8 {
        let mut pose = walker.bind_pose();
        pose[HIPS_AT].translation.z = -swing_step_m * f32::from(tick.saturating_sub(9));
        let model = walker.tick(pose, &frame());
        assert_eq!(walker.is_locked(0), (1..=9).contains(&tick));
        foot_z.push(position(&model, LEFT_FOOT).z);
    }
    for window in foot_z[8..].windows(3) {
        let (previous_step, step) = (window[0] - window[1], window[1] - window[2]);
        assert!(step > 0.0);
        assert!(step - previous_step < 0.6 * swing_step_m);
    }
}

#[test]
fn a_wide_stance_left_by_a_stop_closes_one_step_at_a_time() {
    let mut walker = Walker::new(FootLockSettings {
        settle_step_distance_m: 0.05,
        ..FootLockSettings::default()
    })
    .standing();
    let mut highest_left_m = 0.0_f32;
    let mut model = Vec::new();
    for tick in 0..120_u8 {
        let mut pose = walker.bind_pose();
        pose[HIPS_AT].translation.z = (0.01 * f32::from(tick.saturating_sub(2))).min(0.12) - 0.12;
        let animated = model_matrices(&walker.skeleton, &pose);
        model = walker.tick(pose, &frame());
        assert!(!(walker.is_settling(0) && walker.is_settling(1)));
        let raised_m = position(&model, LEFT_FOOT).y - position(&animated, LEFT_FOOT).y;
        highest_left_m = highest_left_m.max(raised_m);
    }
    assert!(walker.is_locked(0) && walker.is_locked(1));
    assert_near(position(&model, LEFT_FOOT).z, 0.0, 0.02);
    assert_near(position(&model, RIGHT_FOOT).z, 0.0, 0.02);
    assert!(highest_left_m > 0.03);
}

#[test]
fn a_settling_step_starts_and_lands_without_a_jolt() {
    let mut walker = Walker::new(FootLockSettings {
        settle_step_distance_m: 0.05,
        ..FootLockSettings::default()
    })
    .standing();
    let mut ankles = Vec::new();
    let mut stepped = false;
    for tick in 0..90 {
        let mut pose = walker.bind_pose();
        pose[HIPS_AT].translation.z = if tick < 3 { -0.12 } else { 0.0 };
        let model = walker.tick(pose, &frame());
        stepped |= walker.is_settling(0) || walker.is_settling(1);
        ankles.push(position(&model, LEFT_FOOT));
    }
    assert!(stepped);
    assert!(walker.is_locked(0));
    assert_near(ankles[89].z, 0.0, 0.01);
    for window in ankles[3..].windows(3) {
        let acceleration_mps2 = (window[2] - window[1] * 2.0 + window[0]) / (TICK_SEC * TICK_SEC);
        assert!(acceleration_mps2.length() < 35.0);
    }
}

#[test]
fn a_foot_pinned_while_the_body_stands_is_set_flat_on_its_ball() {
    let mut walker = Walker::with_toes(no_settling()).standing();
    let mut planted_ball = Vec3::ZERO;
    let mut model = Vec::new();
    for tick in 0..40_u8 {
        let tip_rad = 0.3 * ((f32::from(tick) - 5.0) / 10.0).clamp(0.0, 1.0);
        let mut pose = walker.bind_pose();
        pose[HIPS_AT].translation.y -= 0.03;
        for foot in [LEFT_FOOT_AT, RIGHT_FOOT_AT] {
            pose[foot].rotation = Quat::from_axis_angle(Vec3::RIGHT, tip_rad);
        }
        model = walker.tick(pose, &frame());
        if tick == 2 {
            planted_ball = position(&model, LEFT_TOES);
        }
    }
    assert!(walker.is_locked(0));
    let ankle_to_ball = position(&model, LEFT_TOES) - position(&model, LEFT_FOOT);
    let pitch_rad = ankle_to_ball
        .y
        .atan2(ankle_to_ball.x.hypot(ankle_to_ball.z));
    assert_near(pitch_rad, (-0.07_f32).atan2(0.13), 0.02);
    assert!(distance(position(&model, LEFT_TOES), planted_ball) < 0.005);
}

#[test]
fn a_foot_caught_moving_as_the_body_stops_slows_into_its_pin() {
    let mut walker = Walker::new(no_settling());
    let mut ankle_z = Vec::new();
    let mut lock_tick = None;
    for tick in 0..20_u8 {
        let speed_mps = if tick < 10 { -1.5 } else { 0.0 };
        walker.state.last_velocity_mps = Some(Vec3::new(0.0, 0.0, speed_mps));
        let mut pose = walker.bind_pose();
        pose[HIPS_AT].translation.z = -1.5 * TICK_SEC * f32::from(tick.min(9));
        let model = walker.tick(pose, &frame());
        ankle_z.push(position(&model, LEFT_FOOT).z);
        if walker.is_locked(0) {
            lock_tick.get_or_insert(tick);
        }
    }
    assert_eq!(lock_tick, Some(10));
    assert!(ankle_z[9] - ankle_z[10] > 0.5 * (ankle_z[8] - ankle_z[9]));
    assert_near(ankle_z[19], ankle_z[18], 1e-3);
}

#[test]
fn the_hips_sink_so_the_legs_reach_feet_pinned_while_the_body_stands() {
    let mut walker = Walker::with_toes(no_settling()).standing();
    let mut planted_ankle_m = 0.0;
    let mut model = Vec::new();
    for tick in 0..60_u8 {
        let progress = ((f32::from(tick) - 5.0) / 15.0).clamp(0.0, 1.0);
        let mut pose = walker.bind_pose();
        pose[HIPS_AT].translation.y -= 0.03 * (1.0 - progress);
        pose[HIPS_AT].translation.z -= 0.25 * progress;
        model = walker.tick(pose, &frame());
        if tick == 2 {
            planted_ankle_m = position(&model, LEFT_FOOT).y;
        }
    }
    assert!(walker.is_locked(0) && walker.is_locked(1));
    assert!(walker.state.pinned_hips_drop_m > 0.01);
    assert_near(position(&model, LEFT_FOOT).y, planted_ankle_m, 0.005);
    assert_near(position(&model, RIGHT_FOOT).y, planted_ankle_m, 0.005);
}

#[test]
fn a_planted_foot_the_leg_cannot_reach_lifts_its_heel_and_keeps_its_ball_on_the_floor() {
    let mut walker = Walker::with_toes(FootLockSettings {
        unlock_distance_m: 0.4,
        ..FootLockSettings::default()
    });
    walker.state.last_velocity_mps = Some(Vec3::FORWARD);
    let (mut planted_ball, mut planted_ankle_m) = (Vec3::ZERO, 0.0);
    let mut model = Vec::new();
    for tick in 0..30_u8 {
        let travel_m = 0.6 * TICK_SEC * f32::from(tick);
        model = walker.tick(walker.bind_pose(), &frame_at_z(-travel_m));
        let ball = position(&model, LEFT_TOES) + Vec3::FORWARD * travel_m;
        if tick == 2 {
            planted_ball = ball;
            planted_ankle_m = position(&model, LEFT_FOOT).y;
        } else if tick > 2 {
            assert!(distance(ball, planted_ball) < 0.005);
        }
    }
    assert!(walker.is_locked(0));
    assert!(position(&model, LEFT_FOOT).y > planted_ankle_m + 0.02);
}

#[test]
fn a_standing_body_rises_until_its_legs_are_as_straight_as_in_the_clip() {
    let mut walker = Walker::with_toes(FootLockSettings {
        pinned_reach_ratio: 0.9,
        ..no_settling()
    })
    .standing();
    walker.state.pinned_hips_drop_m = 0.02;
    for _ in 0..60 {
        walker.tick(walker.bind_pose(), &frame());
    }
    assert!(walker.is_locked(0));
    assert!(walker.state.pinned_hips_drop_m < 0.001);
}

#[test]
fn a_released_foot_catching_up_with_the_clip_lifts_off_the_floor() {
    let mut walker = Walker::new(FootLockSettings {
        swing_clearance_m: 0.2,
        ..FootLockSettings::default()
    });
    let (mut highest_m, mut released) = (0.0_f32, false);
    for tick in 0..40_u8 {
        let mut pose = walker.bind_pose();
        pose[HIPS_AT].translation.z = -1.2 * TICK_SEC * f32::from(tick.saturating_sub(5));
        let animated_ankle_m = position(&model_matrices(&walker.skeleton, &pose), LEFT_FOOT).y;
        let model = walker.tick(pose, &frame());
        released |= tick > 5 && !walker.is_locked(0);
        if released {
            highest_m = highest_m.max(position(&model, LEFT_FOOT).y - animated_ankle_m);
        }
    }
    assert!(released);
    assert!(highest_m > 0.02);
}

#[test]
fn a_low_foot_that_moves_fast_over_the_ground_is_raised() {
    let settings = FootLockSettings {
        swing_clearance_m: 0.16,
        ..FootLockSettings::default()
    };
    let foot_height_at = |speed_mps: f32| {
        let mut walker = Walker::new(settings);
        let mut model = Vec::new();
        for tick in 0..30_u8 {
            let z = -speed_mps * TICK_SEC * f32::from(tick);
            model = walker.tick(walker.bind_pose(), &frame_at_z(z));
        }
        position(&model, LEFT_FOOT).y
    };
    assert_near(foot_height_at(0.0), 0.1, 0.002);
    assert_near(foot_height_at(4.0), settings.swing_clearance_m, 0.005);
}

#[test]
fn a_fast_foot_that_sinks_toward_the_ground_is_lifted_before_it_scrapes() {
    let mut walker = Walker::new(FootLockSettings {
        swing_clearance_m: 0.16,
        ..FootLockSettings::default()
    });
    for tick in 0..12_u8 {
        let mut pose = walker.bind_pose();
        pose[HIPS_AT].translation.y += (0.3 - 0.05 * f32::from(tick)).max(0.0);
        let model = walker.tick(pose, &frame_at_z(-10.0 * TICK_SEC * f32::from(tick)));
        assert!(position(&model, LEFT_FOOT).y > 0.13);
    }
}

#[test]
fn a_pose_that_pushes_a_planted_foot_through_the_floor_is_raised_back_onto_it() {
    let mut walker = Walker::new(FootLockSettings::default());
    let mut model = Vec::new();
    for _ in 0..30 {
        let mut pose = walker.bind_pose();
        pose[HIPS_AT].translation.y -= 0.13;
        model = walker.tick(pose, &frame());
    }
    assert_near(position(&model, LEFT_FOOT).y, 0.0, 0.002);
}

#[test]
fn a_fast_foot_swept_through_the_floor_is_out_of_it_on_the_first_tick() {
    let mut walker = Walker::new(FootLockSettings::default());
    for tick in 0..12_u8 {
        let under = (8..11).contains(&tick);
        let mut pose = walker.bind_pose();
        pose[HIPS_AT].translation.z = -12.0 * TICK_SEC * f32::from(tick);
        if under {
            pose[HIPS_AT].translation.y -= 0.15;
        }
        let model = walker.tick(pose, &frame());
        assert!(!under || position(&model, LEFT_FOOT).y > 0.0);
    }
}

#[test]
fn a_pinned_foot_stays_on_the_tread_it_was_planted_on_while_the_character_steps_up() {
    const KNEE_BEND_RAD: f32 = 0.45;
    let mut walker = Walker::new(FootLockSettings::default());
    let mut bent_pose = walker.bind_pose();
    for thigh in [LEFT_THIGH_AT, RIGHT_THIGH_AT] {
        bent_pose[thigh].rotation = Quat::from_axis_angle(Vec3::RIGHT, KNEE_BEND_RAD);
        bent_pose[thigh + 1].rotation = Quat::from_axis_angle(Vec3::RIGHT, -2.0 * KNEE_BEND_RAD);
        bent_pose[thigh + 2].rotation = Quat::from_axis_angle(Vec3::RIGHT, KNEE_BEND_RAD);
    }
    let ankle_m =
        |pose: &[JointTransform]| position(&model_matrices(&walker.skeleton, pose), LEFT_FOOT).y;
    let crouch_m = ankle_m(&walker.bind_pose()) - ankle_m(&bent_pose);
    let mut planted_y = None;
    for tick in 0..30_u8 {
        let climbed_m = |start: f32| 0.2 * ((f32::from(tick) - start) / 10.0).clamp(0.0, 1.0);
        let (rise_m, seen_m) = (climbed_m(10.0), climbed_m(12.0));
        let mut pose = bent_pose.clone();
        pose[HIPS_AT].translation.y += crouch_m - seen_m;
        let frame = LocomotionFrame {
            entity_position: WorldPosition::new(0.0, f64::from(rise_m), 0.0),
            foot_floor_m: [-seen_m; 2],
            ..frame()
        };
        let model = walker.tick(pose, &frame);
        if tick == 0 {
            continue; // The first tick has no speed yet.
        }
        assert!(walker.is_locked(0));
        let ankle_y = rise_m + position(&model, LEFT_FOOT).y;
        assert_near(ankle_y, *planted_y.get_or_insert(ankle_y), 2e-3);
    }
}

#[test]
fn a_foot_standing_on_a_tread_above_the_origin_of_the_character_is_planted() {
    let mut walker = Walker::new(FootLockSettings::default());
    for _ in 0..3 {
        let mut pose = walker.bind_pose();
        pose[HIPS_AT].translation.y += 0.2;
        let frame = LocomotionFrame {
            foot_floor_m: [0.2; 2],
            ..frame()
        };
        walker.tick(pose, &frame);
    }
    assert!(walker.is_locked(0) && walker.is_locked(1));
    assert!(walker.state.feet[0].lift_m < 1e-4);
}
