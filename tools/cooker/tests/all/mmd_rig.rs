use std::collections::BTreeMap;
use std::f32::consts::PI;

use plana_asset::mmd_rig::{AngleLimits, Append, IkChain, IkLink, MmdRig};
use plana_cooker::mmd_rig::build_mmd_rig;
use plana_core::error::{ErrorCode, Result};
use plana_core::json::Json;
use plana_core::math::Vec3;

use crate::assert_fails;

#[test]
fn a_rig_is_the_same_after_its_json_text_and_bad_joints_are_refused() {
    let rig = MmdRig {
        evaluation_order: (0..7).collect(),
        ik_chains: vec![IkChain {
            ik_joint: 4,
            effector_joint: 3,
            loop_count: 40,
            limit_angle: 1.0,
            links: vec![
                IkLink {
                    joint: 2,
                    limits: Some(AngleLimits::between(
                        Vec3::new(0.0087, 0.0, 0.0),
                        Vec3::new(PI, 0.0, 0.0),
                    )),
                },
                IkLink {
                    joint: 1,
                    limits: None,
                },
            ],
        }],
        appends: vec![Append {
            joint: 5,
            source: 1,
            ratio: 0.5,
            rotation: true,
            translation: false,
            local: false,
        }],
    };
    let text = rig.to_json_text();
    let parsed = MmdRig::from_json_text(text.as_bytes(), 7).unwrap();
    assert_eq!(parsed.evaluation_order, rig.evaluation_order);
    assert_eq!(parsed.ik_chains[0].effector_joint, 3);
    assert_eq!(
        parsed.ik_chains[0].links[0].limits,
        rig.ik_chains[0].links[0].limits
    );
    assert_eq!(parsed.ik_chains[0].links[1].limits, None);
    assert_eq!(parsed.appends[0].ratio, 0.5);
    assert_eq!(parsed.to_json_text(), text);

    let too_few_joints = MmdRig::from_json_text(text.as_bytes(), 4).unwrap_err();
    assert_eq!(too_few_joints.code, ErrorCode::InvalidData);
    let wrong_type = r#"{"version":1,"order":[0],"ik":[{"joint":0,"effector":"x"}]}"#;
    assert!(MmdRig::from_json_text(wrong_type.as_bytes(), 7).is_err());
    assert!(MmdRig::from_json_text(b"not json", 7).is_err());
    let misspelled = r#"{"version":1,"order":[0],"append":[{"joint":0,"source":1,"ratoi":0.5}]}"#;
    let error = assert_fails(MmdRig::from_json_text(misspelled.as_bytes(), 7), "'ratoi'");
    assert!(error.to_string().contains("append[0]"));
}

/// glTF nodes 10 to 13 are skeleton joints 0 to 3; node 20 has no joint.
fn build(gltf: &str) -> Result<MmdRig> {
    let node_to_joint = BTreeMap::from([(10, 0), (11, 1), (12, 2), (13, 3)]);
    build_mmd_rig(&Json::parse(gltf.as_bytes()).unwrap(), &node_to_joint)
}

#[test]
fn the_rig_comes_from_the_pmx_converters_extras() {
    let rig = build(
        r#"{
        "asset": {"version": "2.0"},
        "extras": {"mmd": {
            "bones": [
                {"node": 10, "layer": 0, "after_physics": false},
                {"node": 11, "layer": 1, "after_physics": false},
                {"node": 12, "layer": 0, "after_physics": true},
                {"node": 13, "layer": 0, "after_physics": false},
                {"node": 20, "layer": 0, "after_physics": false}
            ],
            "ik": [
                {"node": 13, "target": 12, "loop_count": 30, "limit_angle": 0.5,
                 "links": [{"node": 11, "limit_min": [0.01, 0.0, 0.0], "limit_max": [3.0, 0.0, 0.0]}]},
                {"node": 13, "target": 12, "loop_count": 30, "limit_angle": 0.5, "links": [{"node": 20}]}
            ],
            "append": [
                {"node": 11, "source": 10, "ratio": -0.5, "rotation": true, "translation": false, "local": false},
                {"node": 20, "source": 10, "ratio": 1.0, "rotation": true, "translation": false, "local": false}
            ]
        }}
    }"#,
    )
    .unwrap();
    assert_eq!(rig.evaluation_order, [0, 3, 1, 2]);
    let [chain] = &rig.ik_chains[..] else {
        panic!("the chain through a node without a joint is left out");
    };
    assert_eq!(
        (chain.ik_joint, chain.effector_joint, chain.loop_count),
        (3, 2, 30)
    );
    assert_eq!(chain.links.len(), 1);
    assert!(chain.links[0].limits.is_some());
    assert_eq!(rig.appends.len(), 1);
    assert_eq!(rig.appends[0].ratio, -0.5);

    assert!(build(r#"{"asset":{}}"#).unwrap().is_empty());
}

#[test]
fn a_mistake_in_the_extras_is_named_with_its_place() {
    let wrong_type = r#"{"extras": {"mmd": {"ik": [{"node": 13, "loop_count": "many"}]}}}"#;
    assert_fails(build(wrong_type), "extras.mmd.ik[0].loop_count");
    let misspelled = r#"{"extras": {"mmd": {"append": [{"node": 11, "ratoi": 0.5}]}}}"#;
    assert_fails(build(misspelled), "ratoi");
    // Only the converter's own part is checked.
    let with_others = r#"{"extras": {"author": "someone", "mmd": {"bones": [{"node": 10}]}}}"#;
    assert_eq!(build(with_others).unwrap().evaluation_order, [0]);
}

#[test]
fn ik_limits_out_of_range_become_the_nearest_allowed_ones() {
    let rig = build(
        r#"{"extras": {"mmd": {"ik": [
            {"node": 13, "target": 12, "limit_angle": 0.0, "loop_count": 0, "links": [{"node": 11}]},
            {"node": 13, "target": 12, "limit_angle": -1.0, "loop_count": 5000, "links": [{"node": 11}]},
            {"node": 13, "target": 12, "limit_angle": 0.25, "links": [{"node": 11}]}
        ]}}}"#,
    )
    .unwrap();
    let mut limits = Vec::new();
    for chain in &rig.ik_chains {
        limits.push((chain.limit_angle, chain.loop_count));
    }
    // Without an angle it is the PMX default of 2 radians.
    assert_eq!(limits, [(2.0, 1), (2.0, 1024), (0.25, 40)]);
}

/// Every key the PMX converter writes.
const CONVERTED: &str = r#"{
        "asset": {"version": "2.0"},
        "extras": {"mmd": {
            "version": 1,
            "source": {"pmx_version": 2.0, "name": "model", "name_en": "Model"},
            "bones": [
                {"node": 10, "name": "center", "name_sjis": "835a8393835e815b", "layer": 0, "after_physics": false},
                {"node": 11, "name": "leg_l", "name_sjis": "8db691ab", "layer": 0, "after_physics": false},
                {"node": 12, "name": "knee_l", "name_sjis": "8db682d082b4", "layer": 0, "after_physics": false},
                {"node": 13, "name": "leg_ik_l", "name_sjis": "8db691ab8268826a", "layer": 1, "after_physics": false}
            ],
            "ik": [
                {"node": 13, "name": "leg_ik_l", "target": 12, "loop_count": 40, "limit_angle": 2.0,
                 "links": [{"node": 11, "limit_min": [0.01, 0.0, 0.0], "limit_max": [3.0, 0.0, 0.0]}, {"node": 10}]}
            ],
            "append": [
                {"node": 11, "name": "leg_l", "source": 10, "ratio": 0.5, "rotation": true, "translation": false,
                 "local": false}
            ],
            "rigid_bodies": [
                {"name": "hair", "node": 12, "group": 1, "collides_with": [0, 2], "shape": "capsule", "size": [0.1, 0.4],
                 "position": [0.0, 1.5, 0.0], "rotation": [0.0, 0.0, 0.0], "mass": 1.0, "linear_damping": 0.5,
                 "angular_damping": 0.5, "restitution": 0.0, "friction": 0.5, "mode": "dynamic"}
            ],
            "joints": [
                {"name": "hair_joint", "rigid_a": 0, "rigid_b": 0, "position": [0.0, 1.5, 0.0], "rotation": [0.0, 0.0, 0.0],
                 "translation_min": [0.0, 0.0, 0.0], "translation_max": [0.0, 0.0, 0.0],
                 "rotation_min": [-0.5, 0.0, 0.0], "rotation_max": [0.5, 0.0, 0.0],
                 "spring_translation": [0.0, 0.0, 0.0], "spring_rotation": [0.0, 0.0, 0.0]}
            ],
            "morphs": [
                {"name": "a", "name_sjis": "82a0", "name_en": "a", "panel": 3, "kind": "vertex", "target": 0}
            ]
        }}
}"#;

#[test]
fn every_key_the_pmx_converter_writes_is_read() {
    let rig = build(CONVERTED).unwrap();
    assert_eq!(rig.evaluation_order, [0, 1, 2, 3]);
    assert_eq!(rig.ik_chains.len(), 1);
    assert_eq!(rig.ik_chains[0].links.len(), 2);
    assert_eq!(rig.appends.len(), 1);
    assert_eq!(rig.appends[0].ratio, 0.5);

    let misspelled = CONVERTED.replacen(r#""layer""#, r#""nmae": "typo", "layer""#, 1);
    let error = assert_fails(build(&misspelled), "extras.mmd.bones[0]");
    assert_eq!(error.code, ErrorCode::InvalidData);
    assert!(error.to_string().contains("'nmae'"));
}
