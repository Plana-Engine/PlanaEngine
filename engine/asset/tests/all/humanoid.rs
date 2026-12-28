use plana_asset::humanoid::{Avatar, BoneId, ExpressionPreset};
use plana_asset::skeleton::{Joint, Skeleton};
use plana_core::error::ErrorCode;

fn avatar_of(joint_names: &[&str]) -> Avatar {
    let joint = |name: &&str| Joint {
        name: (*name).to_owned(),
        ..Joint::default()
    };
    Avatar::from_joint_names(&Skeleton {
        joints: joint_names.iter().map(joint).collect(),
        ..Skeleton::default()
    })
}

#[test]
fn a_3ds_max_biped_maps_to_the_humanoid_by_its_bone_names() {
    let biped = avatar_of(&[
        "Bip001",
        "Bip001 Pelvis",
        "Bip001 Spine",
        "Bip001 Spine1",
        "Bip001 Neck",
        "Bip001 Head",
        "Bip001 HeadNub",
        "Bip001 L Thigh",
        "Bip001 L Calf",
        "Bip001 L Foot",
        "Bip001 L Toe0",
        "Bip001 L Toe0Nub",
        "Bip001 R Thigh",
        "Bip001 R Calf",
        "Bip001 R Foot",
        "Bip001 L Clavicle",
        "Bip001 L UpperArm",
        "Bip001 L Forearm",
        "Bip001 L Hand",
        "Bip001 R UpperArm",
        "Bip001 R Forearm",
        "Bip001 R Hand",
        "Bip001 L Finger0",
        "Bip001 L Finger02",
        "Bip001 L Finger0Nub",
        "Bip001 R Finger1",
        "Bip001 R Finger11",
        "Bip001 R Finger42",
    ]);
    assert_eq!(biped.missing_required_bones(), Vec::<String>::new());
    for (bone, joint) in [
        (BoneId::Hips, "Bip001 Pelvis"),
        (BoneId::Head, "Bip001 Head"),
        (BoneId::LeftShoulder, "Bip001 L Clavicle"),
        (BoneId::LeftToes, "Bip001 L Toe0"),
        (BoneId::RightLowerLeg, "Bip001 R Calf"),
        (BoneId::LeftThumbMetacarpal, "Bip001 L Finger0"),
        (BoneId::LeftThumbDistal, "Bip001 L Finger02"),
        (BoneId::RightIndexProximal, "Bip001 R Finger1"),
        (BoneId::RightIndexIntermediate, "Bip001 R Finger11"),
        (BoneId::RightLittleDistal, "Bip001 R Finger42"),
    ] {
        assert_eq!(biped.bone(bone).joint_name, joint);
    }

    let underscores = avatar_of(&["Bip01_L_UpperArm"]);
    assert_eq!(
        underscores.bone(BoneId::LeftUpperArm).joint_name,
        "Bip01_L_UpperArm"
    );
    let other_rig = avatar_of(&["finger1-1.L"]);
    assert_eq!(other_rig.bone(BoneId::LeftIndexIntermediate).joint_name, "");
}

#[test]
fn upper_body_bones_and_expression_names() {
    assert!(BoneId::RightLittleDistal.is_upper_body());
    assert!(!BoneId::LeftUpperLeg.is_upper_body());
    assert_eq!(ExpressionPreset::LookRight.vrm_name(), "lookRight");
    let parsed = ExpressionPreset::parse("lookRight");
    assert_eq!(parsed, Some(ExpressionPreset::LookRight));
    assert_eq!(ExpressionPreset::parse("invalid"), None);
}

#[test]
fn an_avatar_file_with_wrong_value_types_is_refused_with_a_reason() {
    let malformed = br#"{
        "schema_version": "bad_type",
        "skeleton_path": null,
        "bones": {"hips": {"joint_name": null, "joint_index": "bad"}},
        "sockets": [{"name": null, "parent_bone": 123, "local_offset": ["bad"]}],
        "expressions": [{"is_binary": "nope", "morphs": [{"mesh": null, "index": "x"}]}]
    }"#;
    let error = Avatar::from_json_text(malformed, None).unwrap_err();
    assert_eq!(error.code, ErrorCode::InvalidData);
    assert!(error.to_string().contains("schema_version"), "{error}");
}
