use std::f32::consts::{FRAC_PI_2, PI};
use std::sync::Arc;

use plana_anim::components::{AnimationClipPlayer, AnimationGraphPlayer, Animator};
use plana_anim::retarget::RetargetRig;
use plana_asset::animation::AnimationClip;
use plana_asset::format::{AnimationChannelRecord, Interpolation, TargetProperty};
use plana_asset::humanoid::{Avatar, BoneId};
use plana_asset::mmd_rig::{AngleLimits, IkChain, IkLink, MmdRig};
use plana_asset::skeleton::Skeleton;
use plana_core::asset_path::{AnimationClipPath, AnimationGraphPath};
use plana_core::math::{Mat4, Quat, Vec3, extract_rotation};
use plana_core::string_id::StringId;
use plana_world::entity::EntityId;

use crate::stage::{
    BLEND_SPACE_GRAPH, HUMAN, MadeCharacter, Stage, VROID, avatar_of, held_rotation_clip,
};
use crate::{assert_near, skeleton};

const LEFT_LEG: [BoneId; 4] = [
    BoneId::Hips,
    BoneId::LeftUpperLeg,
    BoneId::LeftLowerLeg,
    BoneId::LeftFoot,
];

fn same_rotation(a: Quat, b: Quat) -> bool {
    a.dot(b).abs() > 0.99999
}

#[test]
fn two_rigs_with_different_rest_poses_take_the_same_pose_from_one_graph() {
    let mut stage = Stage::new();
    let human = stage.spawn_with_graph("Human", HUMAN, BLEND_SPACE_GRAPH);
    let vroid = stage.spawn_with_graph("Vroid", VROID, BLEND_SPACE_GRAPH);
    stage.ticks(1);
    assert!(stage.model_matrices(vroid).iter().all(Mat4::is_finite));

    let head_y = |entity| stage.bone_position(entity, BoneId::Head).y;
    assert!(head_y(human) > head_y(vroid) + 0.12);
    let direction = |entity, from, to| {
        (stage.bone_position(entity, to) - stage.bone_position(entity, from)).normalize()
    };
    let arm_slope = |entity| direction(entity, BoneId::LeftUpperArm, BoneId::LeftHand).y;
    assert_near(arm_slope(human), arm_slope(vroid), 0.18);
    let forearm = direction(vroid, BoneId::LeftLowerArm, BoneId::LeftHand);
    let finger = direction(vroid, BoneId::LeftIndexProximal, BoneId::LeftIndexDistal);
    assert!(forearm.dot(finger) > 0.55);
}

#[test]
fn retargeted_hips_travel_as_far_as_the_legs_are_long_however_high_the_hips_sit() {
    let leg = |hips_height_m: f32, leg_length_m: f32| {
        let half = Vec3::new(0.0, -leg_length_m * 0.5, 0.0);
        let leg = skeleton(&[
            ("Hips", None, Vec3::new(0.0, hips_height_m, 0.0)),
            (
                "Thigh",
                Some(0),
                Vec3::new(0.0, leg_length_m - hips_height_m, 0.0),
            ),
            ("Calf", Some(1), half),
            ("Foot", Some(2), half),
        ]);
        let bones: Vec<_> = LEFT_LEG.into_iter().zip(0..).collect();
        let avatar = Avatar {
            reference_hips_height_m: hips_height_m,
            ..avatar_of(&leg, &bones)
        };
        (leg, avatar)
    };
    let (source, source_avatar) = leg(0.88, 0.8);
    let (target, target_avatar) = leg(1.1, 0.84);
    let rig = RetargetRig::new(Arc::new(source), &source_avatar, &target, &target_avatar);
    assert_near(rig.leg_length_scale, 0.84 / 0.8, 1e-5);
}

fn hips(name: &'static str, t_pose: Quat) -> MadeCharacter {
    let skeleton = skeleton(&[("Hips", None, Vec3::new(0.0, 0.94, 0.0))]);
    let mut avatar = avatar_of(&skeleton, &[(BoneId::Hips, 0)]);
    let hips = &mut avatar.bones[BoneId::Hips as usize];
    hips.bind_model_rotation = t_pose;
    hips.t_pose_model_rotation = t_pose;
    MadeCharacter {
        name,
        skeleton,
        avatar: Some(avatar),
    }
}

fn play(stage: &mut Stage, entity: EntityId, clip: &AnimationClip) {
    const CLIP: &str = "engine://made/anim_Played";
    stage.add_made(CLIP, clip.clone());
    let player = AnimationClipPlayer {
        clip_asset_path: Some(AnimationClipPath::from_text(CLIP)),
        ..AnimationClipPlayer::default()
    };
    stage.world.insert(entity, player);
}

fn lean_from(source_avatar_path: &str) -> AnimationClip {
    AnimationClip {
        source_avatar_path: Some(source_avatar_path.to_owned()),
        ..held_rotation_clip(0, Quat::from_axis_angle(Vec3::X, 0.6))
    }
}

#[test]
fn two_avatars_on_one_skeleton_do_not_share_their_retargeting() {
    let turned_pose = Quat::from_axis_angle(Vec3::Y, FRAC_PI_2);
    let poses = |t_poses: &[Quat]| {
        let mut stage = Stage::without_content();
        stage.spawn_made(&hips("source", Quat::IDENTITY));
        let lean = lean_from("engine://made/source/avatar");
        let characters: Vec<_> = t_poses
            .iter()
            .zip(["first", "second"])
            .map(|(t_pose, name)| {
                let entity = stage.spawn_on_shared_skeleton(&hips(name, *t_pose));
                play(&mut stage, entity, &lean);
                entity
            })
            .collect();
        stage.ticks(1);
        let shown = characters
            .iter()
            .map(|entity| stage.model_matrices(*entity)[0]);
        shown
            .map(|hips| extract_rotation(&hips))
            .collect::<Vec<_>>()
    };
    let plain_alone = poses(&[Quat::IDENTITY])[0];
    let turned_alone = poses(&[turned_pose])[0];
    assert!(!same_rotation(plain_alone, turned_alone));
    let together = poses(&[Quat::IDENTITY, turned_pose]);
    assert!(same_rotation(together[0], plain_alone));
    assert!(same_rotation(together[1], turned_alone));
}

#[test]
fn a_clip_whose_source_avatar_or_its_skeleton_is_missing_is_not_played_by_joint_index() {
    let mut stage = Stage::without_content();
    let character = stage.spawn_made(&hips("target", Quat::IDENTITY));
    let without_skeleton = Avatar {
        skeleton_path: "engine://made/nowhere/skeleton".to_owned(),
        ..hips("nowhere", Quat::IDENTITY).avatar.unwrap()
    };
    let path = "engine://made/nowhere/avatar";
    stage.assets.add_made_avatar(path, without_skeleton);
    for source in [path, "engine://made/no_such_model/avatar"] {
        play(&mut stage, character, &lean_from(source));
        stage.ticks(1);
        let shown = extract_rotation(&stage.model_matrices(character)[0]);
        assert!(same_rotation(shown, Quat::IDENTITY), "{source}");
    }
}

const MMD_THIGH: u32 = 2;
const MMD_LEG_IK: u32 = 5;

/// The IK bone stands on the ankle; its chain bends the knee and turns the thigh.
fn mmd_leg() -> MadeCharacter {
    let mut skeleton: Skeleton = skeleton(&[
        ("root", None, Vec3::ZERO),
        ("hips", Some(0), Vec3::new(0.0, 0.9, 0.0)),
        ("thigh", Some(1), Vec3::new(0.1, 0.0, 0.0)),
        ("shin", Some(MMD_THIGH), Vec3::new(0.0, -0.45, 0.0)),
        ("foot", Some(3), Vec3::new(0.0, -0.40, 0.0)),
        ("leg_ik", Some(0), Vec3::new(0.1, 0.05, 0.0)),
    ]);
    skeleton.mmd_rig = MmdRig {
        evaluation_order: (0..=MMD_LEG_IK).collect(),
        ik_chains: vec![IkChain {
            ik_joint: MMD_LEG_IK,
            effector_joint: 4,
            loop_count: 40,
            limit_angle: 1.0,
            links: vec![
                IkLink {
                    joint: 3,
                    limits: Some(AngleLimits::between(
                        Vec3::new(0.0087, 0.0, 0.0),
                        Vec3::new(PI, 0.0, 0.0),
                    )),
                },
                IkLink {
                    joint: MMD_THIGH,
                    limits: None,
                },
            ],
        }],
        appends: Vec::new(),
    };
    let bones: Vec<_> = LEFT_LEG.into_iter().zip(1..).collect();
    MadeCharacter {
        name: "mmd",
        avatar: Some(Avatar {
            reference_hips_height_m: 0.9,
            ..avatar_of(&skeleton, &bones)
        }),
        skeleton,
    }
}

#[test]
fn a_clip_retargeted_to_an_mmd_rig_keeps_its_legs_and_the_own_clip_of_the_rig_solves_ik() {
    const RETARGETED: &str = "engine://made/anim_Retargeted";
    const OWN: &str = "engine://made/anim_Own";
    const IK_OFF: &str = "engine://made/anim_IkOff";
    let kick = Quat::from_axis_angle(Vec3::X, -0.6);
    let source = {
        let skeleton = skeleton(&[
            ("hips", None, Vec3::new(0.0, 0.9, 0.0)),
            ("thigh", Some(0), Vec3::new(0.1, 0.0, 0.0)),
            ("shin", Some(1), Vec3::new(0.0, -0.45, 0.0)),
            ("foot", Some(2), Vec3::new(0.0, -0.40, 0.0)),
        ]);
        let bones: Vec<_> = LEFT_LEG.into_iter().zip(0..).collect();
        MadeCharacter {
            name: "source",
            avatar: Some(Avatar {
                reference_hips_height_m: 0.9,
                ..avatar_of(&skeleton, &bones)
            }),
            skeleton,
        }
    };
    let retargeted = AnimationClip {
        source_avatar_path: Some("engine://made/source/avatar".to_owned()),
        ..held_rotation_clip(1, kick)
    };
    let own = held_rotation_clip(MMD_THIGH, kick);
    let mut ik_off = own.clone();
    ik_off.channels.push(AnimationChannelRecord {
        target_joint_index: MMD_LEG_IK,
        target_property: TargetProperty::IkEnabled,
        interpolation: Interpolation::Step,
        sample_count: 1,
        first_value_index: ik_off.keyframe_values.len() as u32,
        value_arity: 1,
        ..AnimationChannelRecord::default()
    });
    ik_off.keyframe_values.push(0.0);

    let thigh_kicks = |clip: &str, through_graph: bool, upper_body_action: &str| {
        let mut stage = Stage::new();
        stage.spawn_made(&source);
        let entity = stage.spawn_made(&mmd_leg());
        stage.add_made(RETARGETED, retargeted.clone());
        stage.add_made(OWN, own.clone());
        stage.add_made(IK_OFF, ik_off.clone());
        let animator = Animator {
            upper_body_action: StringId::named(upper_body_action),
            ..Animator::default()
        };
        stage.world.insert(entity, animator);
        let clip = AnimationClipPath::from_text(clip);
        if through_graph {
            let player = AnimationGraphPlayer {
                graph: Some(AnimationGraphPath::from_text(BLEND_SPACE_GRAPH)),
                custom_state_name: Some(StringId::new("Kick")),
                override_clip_path: Some(clip),
            };
            stage.world.insert(entity, player);
        } else {
            let player = AnimationClipPlayer {
                clip_asset_path: Some(clip),
                ..AnimationClipPlayer::default()
            };
            stage.world.insert(entity, player);
        }
        stage.ticks(30);
        let thigh = &stage.model_matrices(entity)[MMD_THIGH as usize];
        same_rotation(extract_rotation(thigh), kick)
    };
    for through_graph in [false, true] {
        assert!(thigh_kicks(RETARGETED, through_graph, ""));
        // The leg goes back to the IK bone, as in MMD.
        assert!(!thigh_kicks(OWN, through_graph, ""));
        assert!(thigh_kicks(IK_OFF, through_graph, ""));
        assert!(!thigh_kicks(OWN, through_graph, RETARGETED));
    }
}
