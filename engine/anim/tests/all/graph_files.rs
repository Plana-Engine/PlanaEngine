use plana_anim::graph::{AnimationGraph, Foot, blend_space_weights};
use plana_anim::motion::{MotionClip, Situation};
use plana_core::asset_path::AnimationClipPath;
use plana_core::error::{ErrorCode, Result};
use plana_core::json::Json;
use plana_core::json_library::JsonDocument;
use plana_core::math::Vec2;
use plana_core::reflect::NamedEnum;
use plana_core::string_id::StringId;

use crate::assert_near;
use crate::stage::{BLEND_SPACE_GRAPH, Stage};

fn read(json: &Json) -> Result<AnimationGraph> {
    AnimationGraph::parse(json, "test.animgraph.json")
}
fn parse(text: &str) -> Result<AnimationGraph> {
    read(&Json::parse(text.as_bytes()).unwrap())
}

#[track_caller]
fn refuses(text: &str, names: &[&str]) {
    let error = parse(text).unwrap_err();
    assert_eq!(error.code, ErrorCode::InvalidData);
    for name in names {
        assert!(
            error.message.contains(name),
            "'{name}' is not in: {}",
            error.message
        );
    }
}

#[test]
fn a_bad_graph_is_refused_with_the_place_of_the_fault() {
    refuses(
        r#"{"LocomotionBlendSpace2d": 3}"#,
        &["LocomotionBlendSpace2d", "array"],
    );
    refuses(
        r#"{"LocomotionBlendSpace2d": [{"Velocity": [0, 0]}]}"#,
        &["Clip"],
    );
    refuses(
        r#"{"LocomotionNotifies": {}}"#,
        &["LocomotionNotifies", "array"],
    );
    refuses(r#"{"States": []}"#, &["States", "object"]);
    refuses(r#"{"UpperBodyLayers": []}"#, &["UpperBodyLayers", "object"]);
    refuses(
        r#"{"UpperBodyLayers": {"wave": {"Clip": "engine://a/wave", "SpineFeather": 2}}}"#,
        &["SpineFeather"],
    );
    refuses(r#"{"MotionMatching": {"Clips": 3}}"#, &["Clips"]);
    refuses(
        r#"{"TurnAround": {"DurationSec": "long"}}"#,
        &["DurationSec"],
    );
    refuses(
        r#"{"MotionMatching": {"RootPullRatio": -0.5}}"#,
        &["MotionMatching.RootPullRatio", "0 or more"],
    );
    refuses(
        r#"{"MotionMatching": {"RootPulRatio": 0.5}}"#,
        &["'RootPulRatio'", "RootPullRatio"],
    );
    refuses(
        r#"{"BlendWeightHalfLifeSec": -1}"#,
        &["BlendWeightHalfLifeSec"],
    );
}

#[test]
fn a_blend_space_weighs_a_sample_alone_at_its_velocity_and_adds_up_to_one_elsewhere() {
    let graph = Stage::without_content().graph(BLEND_SPACE_GRAPH);
    let samples: Vec<Vec2> = graph
        .locomotion_samples
        .iter()
        .map(|sample| sample.velocity)
        .collect();
    assert!(samples.len() >= 6);
    let mut weights = Vec::new();
    for (index, velocity) in samples.iter().enumerate() {
        blend_space_weights(&samples, *velocity, &mut weights);
        assert_eq!(weights.len(), samples.len());
        assert_near(weights[index], 1.0, 1e-4);
    }
    for x in -3_i8..=3 {
        for z in -3_i8..=3 {
            let velocity = Vec2::new(f32::from(x) * 1.3, f32::from(z) * 1.9);
            blend_space_weights(&samples, velocity, &mut weights);
            assert!(
                weights
                    .iter()
                    .all(|weight| (-1e-6..=1.0001).contains(weight))
            );
            assert_near(weights.iter().sum(), 1.0, 1e-4);
        }
    }
}

const MOTION_MATCHING: &str = r#"{"MotionMatching": {
    "Clips": {"a/anim_X": {"Mirrored": false}, "a/anim_Y": {"AimSituations": ["Turn", "Stop"], "Cost": 12}}, "SearchIntervalSec": 0.2, "TrajectoryDirectionWeight": 2.0,
    "RootFollowHalfLifeSec": 0.3, "RootPullRatio": 0.25, "MaxRootYawOffsetDeg": 150, "GaitMismatchCost": 5,
    "RunSpeedMps": 2.0, "PredictFromIntent": true, "ActivityMismatchCost": 3.0, "TorsoLeadRatio": 0.4,
    "GaitFromSpeed": true, "GaitFlightAlsoRuns": true, "MinRemainingSec": 0.3,
    "MaxTorsoLeadDeg": 30}}"#;

fn with(root: &str, fields: &str) -> Result<AnimationGraph> {
    let mut root = Json::parse(root.as_bytes()).unwrap();
    root.merge(&Json::parse(fields.as_bytes()).unwrap());
    read(&root)
}

#[test]
fn a_graph_reads_its_motion_matching() {
    let matching = parse(MOTION_MATCHING).unwrap().motion_matching;
    assert!(matching.is_enabled());
    let [first, second, mirror] = &matching.clips[..] else {
        panic!("{:?}", matching.clips);
    };
    let mirrored = MotionClip {
        path: "a/anim_YMirror".to_owned(),
        is_mirror: true,
        ..second.clone()
    };
    assert_eq!(*mirror, mirrored);
    assert_eq!([&first.path, &second.path], ["a/anim_X", "a/anim_Y"]);
    let every = Situation::ALL.iter().map(|(_, situation)| *situation);
    assert!(
        every
            .clone()
            .all(|one| first.plays_in(one, false) && first.plays_in(one, true))
    );
    assert!(second.plays_only_while_aiming() && !first.plays_only_while_aiming());
    let aims: Vec<_> = every.filter(|one| second.plays_in(*one, true)).collect();
    assert_eq!(aims, [Situation::Turn, Situation::Stop]);
    assert_eq!([first.cost, second.cost], [0.0, 12.0]);
    assert_eq!(matching.search_interval_sec, 0.2);
    assert_eq!(matching.weights.trajectory_direction_weight, 2.0);
    assert_eq!(matching.root_follow_half_life_sec, 0.3);
    assert_eq!(matching.root_pull_ratio, 0.25);
    assert_eq!(matching.max_root_yaw_offset_deg, 150.0);
    assert_eq!(matching.gait_mismatch_cost, 5.0);
    assert_eq!(matching.run_speed_mps, 2.0);
    assert_eq!(matching.activity_mismatch_cost, 3.0);
    assert_eq!(matching.torso_lead_ratio, 0.4);
    assert_eq!(matching.max_torso_lead_deg, 30.0);
    assert!(
        matching.predict_from_intent && matching.gait_from_speed && matching.gait_flight_also_runs
    );
    assert_eq!(matching.min_remaining_sec, 0.3);

    let empty = parse("{}").unwrap().motion_matching;
    assert!(!empty.is_enabled());
    assert!(!empty.gait_from_speed && !empty.predict_from_intent && !empty.steady_gait_blend);

    let patched = |fields: &str| {
        let fields = format!(r#"{{"MotionMatching": {fields}}}"#);
        with(MOTION_MATCHING, &fields).map(|graph| graph.motion_matching)
    };
    let arriving =
        patched(r#"{"ClipMovesCapsule": true, "MissGoalCost": 60, "SteerDegPerSec": 45}"#).unwrap();
    assert!(arriving.clip_moves_capsule);
    assert_eq!(arriving.arrival.miss_goal_cost, 60.0);
    assert_eq!(arriving.steer_deg_per_sec, 45.0);
    let costly =
        patched(r#"{"MinCostImprovement": 0.5, "UpperBodyPoseJumpHalfLifeSec": 0.2}"#).unwrap();
    assert_eq!(costly.min_cost_improvement, 0.5);
    assert_eq!(costly.upper_body_pose_jump_half_life_sec, 0.2);
    let hybrid = patched(
        r#"{"SteadyGaitBlend": true, "SteadyGaitHoldSec": 0.5, "SteadyGaitMaxTurnDeg": 15,
            "SteadyGaitMaxRootOffsetM": 0.08}"#,
    )
    .unwrap();
    assert!(hybrid.steady_gait_blend);
    assert_eq!(hybrid.steady_gait_hold_sec, 0.5);
    assert_eq!(hybrid.steady_gait_max_turn_deg, 15.0);
    assert_eq!(hybrid.steady_gait_max_root_offset_m, 0.08);

    for bad in [
        r#"{"SearchIntervalSec": -1}"#,
        r#"{"Clips": {"a/anim_Y": {"Cost": -1}}}"#,
        r#"{"Clips": {"a/anim_Y": {"Situations": ["Jump"]}}}"#,
        r#"{"RootPullRatio": -0.5}"#,
        r#"{"MinRemainingSec": -0.1}"#,
    ] {
        assert!(patched(bad).is_err(), "{bad}");
    }
}

#[test]
fn every_situation_needs_a_clip_and_aiming_does_once_a_clip_is_for_it() {
    let clips = |clips: &str| parse(&format!(r#"{{"MotionMatching": {{"Clips": {clips}}}}}"#));
    const WALK: &str = r#""a": {"Situations": ["Stand", "Start", "Go", "Turn", "TurnBack"]}"#;
    let error = clips(&format!("{{{WALK}}}")).unwrap_err().to_string();
    assert!(error.contains("Stop"), "{error}");
    let whole = clips(&format!(r#"{{{WALK}, "b": {{"Situations": ["Stop"]}}}}"#)).unwrap();
    assert!(!whole.motion_matching.has_aim_clips());
    let error = clips(&format!(
        r#"{{{WALK}, "b": {{"Situations": ["Stop"], "AimSituations": ["Stop"]}}}}"#
    ))
    .unwrap_err()
    .to_string();
    assert!(error.contains("AimSituations"), "{error}");
}

#[test]
fn a_mirror_beside_its_original_is_refused() {
    refuses(
        r#"{"MotionMatching": {"Clips": {"a/anim_X": {}, "a/anim_XMirror": {}}}}"#,
        &["a/anim_XMirror", "migrate_scenes.py"],
    );
}

#[test]
fn an_old_graph_names_the_script_that_groups_its_clips() {
    for old in [
        r#"{"Clips": ["a"]}"#,
        r#"{"ClipCosts": {"a": 2}}"#,
        r#"{"TurnClipMinDeg": 90}"#,
    ] {
        let error = parse(&format!(r#"{{"MotionMatching": {old}}}"#)).unwrap_err();
        let error = error.to_string();
        assert!(error.contains("migrate_scenes.py"), "{old}: {error}");
    }
}

#[test]
fn a_graph_reads_its_turn_around() {
    const TURN: &str =
        r#"{"TurnAround": {"Clips": ["a"], "RunClips": ["b", "c"], "DurationSec": 0.4}}"#;
    let patched = |fields: &str| {
        let fields = format!(r#"{{"TurnAround": {fields}}}"#);
        with(TURN, &fields).map(|graph| graph.turn_around)
    };
    let settings = patched(r#"{"MinSpeedMps": 1.5, "CancelAngleDeg": 60}"#).unwrap();
    assert_eq!(settings.clips, ["a"]);
    assert_eq!(settings.run_clips, ["b", "c"]);
    assert_eq!(settings.duration_sec, 0.4);
    assert_eq!(settings.min_speed_mps, 1.5);
    assert_eq!(settings.cancel_angle_deg.0, 60.0);
    for bad in [
        r#"{"DurationSec": 0}"#,
        r#"{"MinAngleDeg": -1}"#,
        r#"{"EntryWindowSec": 0}"#,
    ] {
        assert!(patched(bad).is_err(), "{bad}");
    }
}

#[test]
fn a_locomotion_notify_may_belong_to_a_foot() {
    let graph = parse(
        r#"{"LocomotionNotifies": [
            {"Event": "FootstepLeft", "Phase": 0.05, "Foot": "left"}, {"Event": "Breath", "Phase": 0.5}]}"#,
    )
    .unwrap();
    let feet: Vec<_> = graph
        .locomotion_notifies
        .iter()
        .map(|notify| notify.foot)
        .collect();
    assert_eq!(feet, [Some(Foot::Left), None]);
    refuses(
        r#"{"LocomotionNotifies": [{"Event": "FootstepLeft", "Phase": 0.05, "Foot": "middle"}]}"#,
        &["Foot"],
    );
}

#[test]
fn a_bad_state_is_refused_with_its_key() {
    let refuses_jump = |fields: &str, names: &[&str]| {
        let jump =
            format!(r#"{{"States": {{"Jumping": {{"Clip": "engine://a/jump", {fields}}}}}}}"#);
        refuses(&jump, names);
    };
    refuses_jump(r#""Loopping": true"#, &["States.Jumping", "'Loopping'"]);
    refuses_jump(
        r#""MovingClips": ["engine://a/jump_run", "a/mirror"]"#,
        &["MovingClips"],
    );
    refuses(
        r#"{"States": {"Jumping": {"Clip": "a/jump"}}}"#,
        &["engine://"],
    );
    refuses_jump(r#""AirClip": "a/air""#, &["AirClip"]);
    refuses_jump(r#""LandClip": "a/land""#, &["LandClip"]);
    for (value, key) in [
        (r#""AirStartSec": -1"#, "AirStartSec"),
        (r#""AirBlendSec": 0"#, "AirBlendSec"),
        (r#""AirFallSpeedMps": 0"#, "AirFallSpeedMps"),
        (r#""AirRiseSpeedMps": 0"#, "AirRiseSpeedMps"),
    ] {
        refuses_jump(&format!(r#""AirClip": "engine://a/air", {value}"#), &[key]);
    }
    for (value, key) in [
        (r#""LandContactSec": -0.1"#, "LandContactSec"),
        (r#""LandBlendOutSec": 0"#, "LandBlendOutSec"),
        (r#""MovingLandMinSpeedMps": -1"#, "MovingLandMinSpeedMps"),
        (r#""MovingLandLeaveSec": -1"#, "MovingLandLeaveSec"),
    ] {
        refuses_jump(
            &format!(r#""LandClip": "engine://a/land", {value}"#),
            &[key],
        );
    }
    for (clips, key) in [
        (
            r#""MovingAirClips": ["engine://a/run_air"]"#,
            "MovingAirClips",
        ),
        (
            r#""LandClip": "engine://a/land", "MovingLandClips": ["engine://a/run_land", "engine://a/run_land_2"]"#,
            "MovingLandClips",
        ),
        (
            r#""AirClip": "engine://a/air", "MovingAirClips": ["a/run_air"]"#,
            "MovingAirClips",
        ),
        (
            r#""LandClip": "engine://a/land", "MovingLandClips": ["a/run_land"]"#,
            "MovingLandClips",
        ),
    ] {
        refuses_jump(
            &format!(r#""MovingClips": ["engine://a/run"], {clips}"#),
            &[key],
        );
    }
    refuses(
        r#"{"States": {"Roll": {"Clip": "engine://a/roll", "OnFinish": "Grounded"}}}"#,
        &["States.Roll.OnFinish"],
    );
    refuses(
        r#"{"States": {"Roll": {"Clip": "engine://a/roll", "OnFinish": "Roll"}}}"#,
        &["States.Roll.OnFinish"],
    );
    refuses(
        r#"{"States": {"Roll": {"Clip": "engine://a/roll", "EnterHalfLifeSec": -1}}}"#,
        &["States.Roll.EnterHalfLifeSec"],
    );
}

#[test]
fn a_graph_reads_its_states() {
    let graph = parse(
        r#"{"States": {
            "Roll": {"Clip": "engine://a/roll", "OnFinish": "Sit", "EnterHalfLifeSec": 0.03},
            "Sit": {"Clip": "engine://a/sit", "Looping": true},
            "Jumping": {
                "Clip": "engine://a/jump", "MovingClips": ["engine://a/run"],
                "AirClip": "engine://a/air", "MovingAirClips": ["engine://a/run_air"], "AirStartSec": 0.1,
                "AirBlendSec": 0.2, "AirRiseSpeedMps": 4, "AirFallSpeedMps": 7,
                "LandClip": "engine://a/land", "MovingLandClips": ["engine://a/run_land"],
                "LandContactSec": 0.05, "LandBlendOutSec": 0.3, "MovingLandMinSpeedMps": 2.5, "MovingLandLeaveSec": 0.1}}}"#,
    )
    .unwrap();
    let state = |name| &graph.states[&StringId::new(name)];
    assert_eq!(state("Roll").on_finish_state, Some(StringId::new("Sit")));
    assert_eq!(state("Roll").enter_half_life_sec, 0.03);
    assert_eq!(state("Sit").enter_half_life_sec, 0.0);
    assert!(state("Sit").looping);
    let jump = state("Jumping");
    let [moving] = &jump.moving_clips[..] else {
        panic!("{:?}", jump.moving_clips);
    };
    let path = |path: &Option<AnimationClipPath>| path.as_ref().unwrap().as_str().to_owned();
    assert_eq!(path(&moving.air_clip_path), "engine://a/run_air");
    assert_eq!(path(&moving.land_clip_path), "engine://a/run_land");
    let air = jump.air.as_ref().unwrap();
    assert_eq!(air.clip_path.as_str(), "engine://a/air");
    assert_eq!(air.start_sec, 0.1);
    assert_eq!(air.blend_sec, 0.2);
    assert_eq!(air.rise_speed_mps, 4.0);
    assert_eq!(air.fall_speed_mps, 7.0);
    let landing = jump.landing.as_ref().unwrap();
    assert_eq!(landing.clip_path.as_str(), "engine://a/land");
    assert_eq!(landing.contact_sec, 0.05);
    assert_eq!(landing.blend_out_sec, 0.3);
    assert_eq!(landing.moving_min_speed_mps, 2.5);
    assert_eq!(landing.moving_leave_sec, 0.1);
    assert!(state("Sit").air.is_none() && state("Sit").landing.is_none());
}
