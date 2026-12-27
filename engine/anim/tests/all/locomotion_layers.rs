use std::f32::consts::FRAC_PI_2;

use plana_anim::clip_channels::{KeySegment, clip_time_sec};
use plana_anim::graph::AnimationGraph;
use plana_anim::locomotion_pose::{air_pose, land_pose_weight, step_pose_back};
use plana_anim::motion::Trajectory;
use plana_anim::pose::JointTransform;
use plana_anim::pose_adjustment::blend_upper_body_layer;
use plana_anim::sampling::sample_clip;
use plana_asset::animation::AnimationClip;
use plana_asset::format::{AnimationChannelRecord, Interpolation, TargetProperty};
use plana_core::json::Json;
use plana_core::math::{Quat, Vec3, yaw_forward_xz};
use plana_platform::json_library::JsonDocument;

use crate::{assert_near, skeleton};

#[test]
fn the_air_pose_fades_in_after_its_start_and_follows_the_vertical_speed() {
    for (since_start_sec, weight) in [(-0.1, 0.0), (0.05, 0.25), (0.5, 1.0)] {
        assert_near(
            air_pose(since_start_sec, 0.2, 0.0, 5.0, 6.0).weight,
            weight,
            1e-6,
        );
    }
    for (vertical_speed_mps, clip_fraction) in [
        (5.0, 0.0),
        (8.0, 0.0),
        (0.0, 5.0 / 11.0),
        (-0.5, 0.5),
        (-6.0, 1.0),
        (-9.0, 1.0),
    ] {
        let air = air_pose(1.0, 0.2, vertical_speed_mps, 5.0, 6.0);
        assert_near(air.clip_fraction, clip_fraction, 1e-6);
    }
}

#[test]
fn the_landing_clip_plays_at_full_weight_and_fades_out_over_its_end() {
    let weight = |landing_time_sec| land_pose_weight(landing_time_sec, 1.0, 0.2);
    assert_eq!(weight(0.0), Some(1.0));
    assert_eq!(weight(0.5), Some(1.0));
    assert_near(weight(0.9).unwrap(), 0.5, 1e-5);
    assert_eq!(weight(1.0), None);
    assert_eq!(weight(1.5), None);
}

fn straight_path() -> Trajectory {
    let forward = yaw_forward_xz(0.0);
    let mut path = Trajectory::default();
    path.future.positions_m = [1.0, 2.0, 3.0].map(|ahead_m| forward * ahead_m);
    path.future.directions = [forward; 3];
    path
}

fn with_last_step(yaw_deg: f32, length_m: f32) -> Trajectory {
    let mut path = straight_path();
    let positions_m = &mut path.future.positions_m;
    positions_m[2] = positions_m[1] + yaw_forward_xz(yaw_deg.to_radians()) * length_m;
    path
}

#[test]
fn a_path_turns_once_its_last_step_or_a_predicted_facing_leaves_the_facing_by_the_angle() {
    assert!(!straight_path().turns(90.0));
    assert!(straight_path().turns(0.0));
    assert!(with_last_step(70.0, 2.0).turns(60.0));
    assert!(!with_last_step(70.0, 2.0).turns(80.0));
    assert!(with_last_step(-100.0, 0.5).turns(90.0));

    let mut path = with_last_step(0.0, 0.0);
    assert!(!path.turns(90.0));
    assert!(path.turns(0.0));
    path.future.directions[2] = yaw_forward_xz(70.0_f32.to_radians()) * 2.0;
    assert!(path.turns(60.0));
    assert!(!path.turns(80.0));
}

#[test]
fn a_graph_marks_its_turn_clips_by_name() {
    let turn_clips = |matching: &str| {
        let text = format!(r#"{{"MotionMatching": {{{matching}}}}}"#);
        let json = Json::parse(text.as_bytes()).unwrap();
        let graph = AnimationGraph::parse(&json, "test.json").unwrap();
        let clips = graph.motion_matching.clips.iter();
        clips.map(|clip| clip.turns).collect::<Vec<_>>()
    };
    let clips = r#""Clips": ["walk", "pivot", "run", "pivot_run"]"#;
    let named = format!(r#"{clips}, "TurnClips": ["pivot_run", "pivot"]"#);
    assert_eq!(turn_clips(&named), [false, true, false, true]);
    assert_eq!(turn_clips(clips), [false; 4]);
}

/// The x of a joint that a clip moves through these keys.
fn sample_x(keys: &[(f32, f32)], time_sec: f32) -> f32 {
    let clip = AnimationClip {
        duration_sec: keys[keys.len() - 1].0,
        keyframe_times: keys.iter().map(|key| key.0).collect(),
        keyframe_values: keys.iter().flat_map(|key| [key.1, 0.0, 0.0]).collect(),
        channels: vec![AnimationChannelRecord {
            target_property: TargetProperty::Translation,
            interpolation: Interpolation::Linear,
            sample_count: keys.len() as u32,
            value_arity: 3,
            ..AnimationChannelRecord::default()
        }],
        ..AnimationClip::default()
    };
    let mut pose = Vec::new();
    sample_clip(
        &skeleton(&[("Root", None, Vec3::ZERO)]),
        &clip,
        time_sec,
        false,
        &mut pose,
    );
    pose[0].translation.x
}

#[test]
fn a_clip_stays_on_its_keys_line_in_a_short_span_between_two_long_ones() {
    const SHORT_SEC: f32 = 1.0 / 30.0;
    // The cooker keeps no key where the motion is straight, so its keys lie seconds or one frame apart.
    let uneven = [
        (0.0, 0.0),
        (1.0, 1.0),
        (1.0 + SHORT_SEC, 1.1),
        (2.0 + SHORT_SEC, 0.0),
    ];
    assert_near(sample_x(&uneven, 1.0 + SHORT_SEC * 0.5), 1.05, 0.02);

    // Even keys curve as Catmull-Rom does, at the ends too.
    let even = |values: [f32; 4]| {
        let times = [0.0, SHORT_SEC, 2.0 * SHORT_SEC, 3.0 * SHORT_SEC];
        [0, 1, 2, 3].map(|key| (times[key], values[key]))
    };
    let middle = sample_x(&even([0.0, 1.0, 1.0, 0.0]), SHORT_SEC * 1.5);
    assert_near(middle, 1.125, 1e-3);
    let start = sample_x(&even([0.0, 1.0, 3.0, 0.0]), SHORT_SEC * 0.5);
    assert_near(start, 0.375, 1e-3);
}

#[test]
fn only_keys_as_far_apart_as_a_capture_has_them_are_joined_by_a_curve() {
    let parabola = |spacing_sec: f32, time_sec| {
        let keys: Vec<_> = (0_u8..=60)
            .map(|key| f32::from(key) * spacing_sec)
            .take_while(|key_sec| *key_sec < 1.001)
            .map(|key_sec| (key_sec, key_sec * key_sec))
            .collect();
        sample_x(&keys, time_sec)
    };
    const CAPTURED_SEC: f32 = 1.0 / 30.0;
    let between_sec = 0.5 + CAPTURED_SEC * 0.5;
    assert_near(
        parabola(CAPTURED_SEC, between_sec),
        between_sec * between_sec,
        1e-5,
    );
    assert_near(parabola(CAPTURED_SEC, 0.5), 0.25, 1e-5);
    for spacing_sec in [1.0 / 60.0, 1.0 / 10.0] {
        let straight = f32::midpoint(0.25, (0.5 + spacing_sec) * (0.5 + spacing_sec));
        assert_near(
            parabola(spacing_sec, 0.5 + spacing_sec * 0.5),
            straight,
            1e-5,
        );
    }
}

#[test]
fn a_time_outside_the_keys_holds_the_last_one_and_a_cut_shows_what_comes_after_it() {
    let times = [0.0, 1.0, 1.0, 3.0];
    let segment = |time_sec, interpolation| {
        let found = KeySegment::find(&times, time_sec, interpolation);
        (found.from, found.to, found.alpha)
    };
    assert_eq!(segment(-1.0, Interpolation::Linear), (0, 0, 0.0));
    assert_eq!(segment(5.0, Interpolation::Linear), (3, 3, 0.0));
    assert_eq!(segment(0.25, Interpolation::Linear), (0, 1, 0.25));
    assert_eq!(segment(0.25, Interpolation::Step), (0, 1, 0.0));
    assert_eq!(segment(1.0, Interpolation::Linear), (2, 3, 0.0));
    assert_eq!(KeySegment::find(&[2.0], 9.0, Interpolation::Linear).to, 0);

    let mut clip = AnimationClip {
        duration_sec: 2.0,
        ..AnimationClip::default()
    };
    assert_eq!(clip_time_sec(&clip, 5.0, true), 1.0);
    assert_eq!(clip_time_sec(&clip, -0.5, true), 1.5);
    assert_eq!(clip_time_sec(&clip, 5.0, false), 2.0);
    clip.duration_sec = 0.0;
    assert_eq!(clip_time_sec(&clip, 5.0, true), 0.0);
}

fn joint(translation: Vec3, rotation: Quat) -> JointTransform {
    JointTransform {
        translation,
        rotation,
        scale: Vec3::splat(1.0),
    }
}

#[test]
fn a_pose_steps_back_by_a_clips_own_motion_over_a_tick() {
    let turn = Quat::from_axis_angle(Vec3::UP, 0.3);
    let before = [
        joint(Vec3::new(1.0, 0.0, 0.0), Quat::IDENTITY),
        joint(Vec3::new(0.0, 2.0, 0.0), Quat::IDENTITY),
    ];
    let now = [
        joint(Vec3::new(1.5, 0.0, 0.0), turn),
        joint(Vec3::new(0.0, 2.0, 0.25), Quat::IDENTITY),
    ];
    let shown = [
        joint(Vec3::new(4.0, 1.0, 0.0), turn * turn),
        joint(Vec3::new(0.0, 0.0, 3.0), turn),
    ];
    let mut previous = Vec::new();
    step_pose_back(&now, &before, &shown, &mut previous);
    assert_eq!(previous.len(), 2);
    assert_near(previous[0].translation.x, 3.5, 1e-5);
    assert_near(previous[0].translation.y, 1.0, 1e-5);
    assert_near(previous[1].translation.z, 2.75, 1e-5);
    assert_near(previous[0].rotation.dot(turn).abs(), 1.0, 1e-5);
    assert_near(previous[1].rotation.dot(turn).abs(), 1.0, 1e-5);
}

#[test]
fn an_upper_body_layer_at_full_weight_replaces_the_pose_of_a_joint() {
    let turned = |angle_rad, axis: Vec3| {
        joint(
            Vec3::ZERO,
            Quat::from_axis_angle(axis.normalize(), angle_rad).normalize(),
        )
    };
    let reference = turned(0.85, Vec3::new(0.6, 0.8, 0.0));
    let layer = turned(0.42, Vec3::new(-0.3, 0.4, 0.86));
    for (shown, additive_reference) in [
        (reference, Some(&[reference][..])),
        (turned(FRAC_PI_2, Vec3::RIGHT), None),
    ] {
        let mut pose = [shown];
        blend_upper_body_layer(&mut pose, &[layer], additive_reference, &[1.0], 1.0);
        assert_near(pose[0].rotation.dot(layer.rotation).abs(), 1.0, 1e-5);
    }
}
