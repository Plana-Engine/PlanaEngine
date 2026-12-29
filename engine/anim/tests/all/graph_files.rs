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
        r#"{"locomotion_blend_space_2d": 3}"#,
        &["locomotion_blend_space_2d", "array"],
    );
    refuses(
        r#"{"locomotion_blend_space_2d": [{"velocity": [0, 0]}]}"#,
        &["clip"],
    );
    refuses(
        r#"{"locomotion_notifies": {}}"#,
        &["locomotion_notifies", "array"],
    );
    refuses(r#"{"states": []}"#, &["states", "object"]);
    refuses(
        r#"{"upper_body_layers": []}"#,
        &["upper_body_layers", "object"],
    );
    refuses(
        r#"{"upper_body_layers": {"wave": {"clip": "engine://a/wave", "spine_feather": 2}}}"#,
        &["spine_feather"],
    );
    refuses(r#"{"motion_matching": {"clips": 3}}"#, &["clips"]);
    refuses(
        r#"{"turn_around": {"duration_sec": "long"}}"#,
        &["duration_sec"],
    );
    refuses(
        r#"{"motion_matching": {"root_pull_ratio": -0.5}}"#,
        &["motion_matching.root_pull_ratio", "0 or more"],
    );
    refuses(
        r#"{"motion_matching": {"root_pul_ratio": 0.5}}"#,
        &["'root_pul_ratio'", "root_pull_ratio"],
    );
    refuses(
        r#"{"blend_weight_half_life_sec": -1}"#,
        &["blend_weight_half_life_sec"],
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

const MOTION_MATCHING: &str = r#"{"motion_matching": {
    "clips": {"a/anim_X": {"mirrored": false}, "a/anim_Y": {"aim_situations": ["Turn", "Stop"], "cost": 12}}, "search_interval_sec": 0.2, "trajectory_direction_weight": 2.0,
    "root_follow_half_life_sec": 0.3, "root_pull_ratio": 0.25, "max_root_yaw_offset_deg": 150, "gait_mismatch_cost": 5,
    "run_speed_mps": 2.0, "predict_from_intent": true, "activity_mismatch_cost": 3.0, "torso_lead_ratio": 0.4,
    "gait_from_speed": true, "gait_flight_also_runs": true, "min_remaining_sec": 0.3,
    "max_torso_lead_deg": 30}}"#;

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
        let fields = format!(r#"{{"motion_matching": {fields}}}"#);
        with(MOTION_MATCHING, &fields).map(|graph| graph.motion_matching)
    };
    let arriving =
        patched(r#"{"clip_moves_capsule": true, "miss_goal_cost": 60, "steer_deg_per_sec": 45}"#)
            .unwrap();
    assert!(arriving.clip_moves_capsule);
    assert_eq!(arriving.arrival.miss_goal_cost, 60.0);
    assert_eq!(arriving.steer_deg_per_sec, 45.0);
    let costly =
        patched(r#"{"min_cost_improvement": 0.5, "upper_body_pose_jump_half_life_sec": 0.2}"#)
            .unwrap();
    assert_eq!(costly.min_cost_improvement, 0.5);
    assert_eq!(costly.upper_body_pose_jump_half_life_sec, 0.2);
    let hybrid = patched(
        r#"{"steady_gait_blend": true, "steady_gait_hold_sec": 0.5, "steady_gait_max_turn_deg": 15,
            "steady_gait_max_root_offset_m": 0.08}"#,
    )
    .unwrap();
    assert!(hybrid.steady_gait_blend);
    assert_eq!(hybrid.steady_gait_hold_sec, 0.5);
    assert_eq!(hybrid.steady_gait_max_turn_deg, 15.0);
    assert_eq!(hybrid.steady_gait_max_root_offset_m, 0.08);

    for bad in [
        r#"{"search_interval_sec": -1}"#,
        r#"{"clips": {"a/anim_Y": {"cost": -1}}}"#,
        r#"{"clips": {"a/anim_Y": {"situations": ["Jump"]}}}"#,
        r#"{"root_pull_ratio": -0.5}"#,
        r#"{"min_remaining_sec": -0.1}"#,
    ] {
        assert!(patched(bad).is_err(), "{bad}");
    }
}

#[test]
fn every_situation_needs_a_clip_and_aiming_does_once_a_clip_is_for_it() {
    let clips = |clips: &str| parse(&format!(r#"{{"motion_matching": {{"clips": {clips}}}}}"#));
    const WALK: &str = r#""a": {"situations": ["Stand", "Start", "Go", "Turn", "TurnBack"]}"#;
    let error = clips(&format!("{{{WALK}}}")).unwrap_err().to_string();
    assert!(error.contains("Stop"), "{error}");
    let whole = clips(&format!(r#"{{{WALK}, "b": {{"situations": ["Stop"]}}}}"#)).unwrap();
    assert!(!whole.motion_matching.has_aim_clips());
    let error = clips(&format!(
        r#"{{{WALK}, "b": {{"situations": ["Stop"], "aim_situations": ["Stop"]}}}}"#
    ))
    .unwrap_err()
    .to_string();
    assert!(error.contains("aim_situations"), "{error}");
}

#[test]
fn a_mirror_beside_its_original_is_refused() {
    refuses(
        r#"{"motion_matching": {"clips": {"a/anim_X": {}, "a/anim_XMirror": {}}}}"#,
        &["a/anim_XMirror", "migrate_scenes.py"],
    );
}

#[test]
fn an_old_graph_names_the_script_that_groups_its_clips() {
    for old in [
        r#"{"clips": ["a"]}"#,
        r#"{"clip_costs": {"a": 2}}"#,
        r#"{"turn_clip_min_deg": 90}"#,
    ] {
        let error = parse(&format!(r#"{{"motion_matching": {old}}}"#)).unwrap_err();
        let error = error.to_string();
        assert!(error.contains("migrate_scenes.py"), "{old}: {error}");
    }
}

#[test]
fn a_graph_reads_its_turn_around() {
    const TURN: &str =
        r#"{"turn_around": {"clips": ["a"], "run_clips": ["b", "c"], "duration_sec": 0.4}}"#;
    let patched = |fields: &str| {
        let fields = format!(r#"{{"turn_around": {fields}}}"#);
        with(TURN, &fields).map(|graph| graph.turn_around)
    };
    let settings = patched(r#"{"min_speed_mps": 1.5, "cancel_angle_deg": 60}"#).unwrap();
    assert_eq!(settings.clips, ["a"]);
    assert_eq!(settings.run_clips, ["b", "c"]);
    assert_eq!(settings.duration_sec, 0.4);
    assert_eq!(settings.min_speed_mps, 1.5);
    assert_eq!(settings.cancel_angle_deg.0, 60.0);
    for bad in [
        r#"{"duration_sec": 0}"#,
        r#"{"min_angle_deg": -1}"#,
        r#"{"entry_window_sec": 0}"#,
    ] {
        assert!(patched(bad).is_err(), "{bad}");
    }
}

#[test]
fn a_locomotion_notify_may_belong_to_a_foot() {
    let graph = parse(
        r#"{"locomotion_notifies": [
            {"event": "FootstepLeft", "phase": 0.05, "foot": "left"}, {"event": "Breath", "phase": 0.5}]}"#,
    )
    .unwrap();
    let feet: Vec<_> = graph
        .locomotion_notifies
        .iter()
        .map(|notify| notify.foot)
        .collect();
    assert_eq!(feet, [Some(Foot::Left), None]);
    refuses(
        r#"{"locomotion_notifies": [{"event": "FootstepLeft", "phase": 0.05, "foot": "middle"}]}"#,
        &["foot"],
    );
}

#[test]
fn a_bad_state_is_refused_with_its_key() {
    let refuses_jump = |fields: &str, names: &[&str]| {
        let jump =
            format!(r#"{{"states": {{"Jumping": {{"clip": "engine://a/jump", {fields}}}}}}}"#);
        refuses(&jump, names);
    };
    refuses_jump(r#""loopping": true"#, &["states.Jumping", "'loopping'"]);
    refuses_jump(
        r#""moving_clips": ["engine://a/jump_run", "a/mirror"]"#,
        &["moving_clips"],
    );
    refuses(
        r#"{"states": {"Jumping": {"clip": "a/jump"}}}"#,
        &["engine://"],
    );
    refuses_jump(r#""air_clip": "a/air""#, &["air_clip"]);
    refuses_jump(r#""land_clip": "a/land""#, &["land_clip"]);
    for (value, key) in [
        (r#""air_start_sec": -1"#, "air_start_sec"),
        (r#""air_blend_sec": 0"#, "air_blend_sec"),
        (r#""air_fall_speed_mps": 0"#, "air_fall_speed_mps"),
        (r#""air_rise_speed_mps": 0"#, "air_rise_speed_mps"),
    ] {
        refuses_jump(&format!(r#""air_clip": "engine://a/air", {value}"#), &[key]);
    }
    for (value, key) in [
        (r#""land_contact_sec": -0.1"#, "land_contact_sec"),
        (r#""land_blend_out_sec": 0"#, "land_blend_out_sec"),
        (
            r#""moving_land_min_speed_mps": -1"#,
            "moving_land_min_speed_mps",
        ),
        (r#""moving_land_leave_sec": -1"#, "moving_land_leave_sec"),
    ] {
        refuses_jump(
            &format!(r#""land_clip": "engine://a/land", {value}"#),
            &[key],
        );
    }
    for (clips, key) in [
        (
            r#""moving_air_clips": ["engine://a/run_air"]"#,
            "moving_air_clips",
        ),
        (
            r#""land_clip": "engine://a/land", "moving_land_clips": ["engine://a/run_land", "engine://a/run_land_2"]"#,
            "moving_land_clips",
        ),
        (
            r#""air_clip": "engine://a/air", "moving_air_clips": ["a/run_air"]"#,
            "moving_air_clips",
        ),
        (
            r#""land_clip": "engine://a/land", "moving_land_clips": ["a/run_land"]"#,
            "moving_land_clips",
        ),
    ] {
        refuses_jump(
            &format!(r#""moving_clips": ["engine://a/run"], {clips}"#),
            &[key],
        );
    }
    refuses(
        r#"{"states": {"Roll": {"clip": "engine://a/roll", "on_finish": "Grounded"}}}"#,
        &["states.Roll.on_finish"],
    );
    refuses(
        r#"{"states": {"Roll": {"clip": "engine://a/roll", "on_finish": "Roll"}}}"#,
        &["states.Roll.on_finish"],
    );
    refuses(
        r#"{"states": {"Roll": {"clip": "engine://a/roll", "enter_half_life_sec": -1}}}"#,
        &["states.Roll.enter_half_life_sec"],
    );
}

#[test]
fn a_graph_reads_its_states() {
    let graph = parse(
        r#"{"states": {
            "Roll": {"clip": "engine://a/roll", "on_finish": "Sit", "enter_half_life_sec": 0.03},
            "Sit": {"clip": "engine://a/sit", "looping": true},
            "Jumping": {
                "clip": "engine://a/jump", "moving_clips": ["engine://a/run"],
                "air_clip": "engine://a/air", "moving_air_clips": ["engine://a/run_air"], "air_start_sec": 0.1,
                "air_blend_sec": 0.2, "air_rise_speed_mps": 4, "air_fall_speed_mps": 7,
                "land_clip": "engine://a/land", "moving_land_clips": ["engine://a/run_land"],
                "land_contact_sec": 0.05, "land_blend_out_sec": 0.3, "moving_land_min_speed_mps": 2.5, "moving_land_leave_sec": 0.1}}}"#,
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
