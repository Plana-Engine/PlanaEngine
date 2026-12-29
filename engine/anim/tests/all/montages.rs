use std::f32::consts::FRAC_PI_2;

use plana_anim::components::{
    AnimationClipPlayer, AnimationGraphPlayer, AnimationMontageRequest, AnimationNotifyMessage,
    AnimationRagdollPoseRequest, Animator, FootPlacementRuntime, MontageSlot, Posture,
    RagdollLimbPose, SkinnedMesh,
};
use plana_anim::engine::AnimationEngine;
use plana_anim::runtime::AnimatorRuntime;
use plana_asset::animation::AnimationClip;
use plana_asset::format::{AnimationChannelRecord, Interpolation, TargetProperty};
use plana_asset::humanoid::{Avatar, BoneId};
use plana_asset::skeleton::Joint;
use plana_core::asset_path::{AnimationClipPath, AnimationGraphPath, AvatarPath};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::logging::capture;
use plana_core::math::{Quat, Vec3, WorldPosition, extract_rotation};
use plana_core::reflect::FieldFilter;
use plana_core::string_id::StringId;
use plana_world::components::{
    ANIMATION_WRITE, BoneSocket, BoneSocketRuntime, ChildOf, GAMEPLAY_WRITE, GlobalTransform,
    Transform,
};
use plana_world::entity::EntityId;

use crate::stage::{
    BLEND_SPACE_GRAPH, HUMAN, MadeCharacter, Stage, VROID, avatar_of, rotation_clip,
};
use crate::{TICK_SEC, assert_near, distance, skeleton};

const ROLL: &str = "Rolling";

fn heroine() -> (Stage, EntityId) {
    let mut stage = Stage::new();
    let heroine = stage.spawn_with_graph("Heroine", VROID, BLEND_SPACE_GRAPH);
    (stage, heroine)
}

fn ask_in(stage: &mut Stage, entity: EntityId, slot: MontageSlot, montage: &str) {
    let request = AnimationMontageRequest {
        target: stage.world.entities().make_ref(entity),
        montage: StringId::named(montage),
        slot,
    };
    stage.world.send_request(request);
}
fn ask(stage: &mut Stage, entity: EntityId, state: &str) {
    ask_in(stage, entity, MontageSlot::FullBody, state);
}
fn ask_upper_body(stage: &mut Stage, entity: EntityId, layer: &str) {
    ask_in(stage, entity, MontageSlot::UpperBody, layer);
}

fn walk(stage: &mut Stage, entity: EntityId) {
    stage.steer(entity, |input| {
        input.local_move_velocity_xz_mps.y = -2.5;
        input.locomotion_speed_mps = 2.5;
    });
}

/// How often each of the events came in this many ticks.
fn count_events<const N: usize>(stage: &mut Stage, ticks: usize, events: [&str; N]) -> [usize; N] {
    let mut counts = [0; N];
    for _ in 0..ticks {
        stage.world.clear_messages();
        stage.ticks(1);
        for message in stage.world.messages::<AnimationNotifyMessage>() {
            for (count, event) in counts.iter_mut().zip(events) {
                *count += usize::from(message.event_name == StringId::new(event));
            }
        }
    }
    counts
}

/// Moves the entity as its clip asks, as the gameplay does.
fn ticks_with_root_motion(stage: &mut Stage, entity: EntityId, count: usize) {
    for _ in 0..count {
        stage.ticks(1);
        let step = stage.run(entity).pending_root_motion.entity_step.unwrap();
        let mut transform = stage.world.expect::<Transform>(entity).clone();
        let step_in_world_m = transform.rotation * step.translation_m;
        transform.position = transform.position.translated(step_in_world_m);
        transform.rotation = Quat::from_axis_angle(Vec3::Y, step.yaw_rad) * transform.rotation;
        stage.world.insert(entity, transform);
    }
}

#[test]
fn a_montage_goes_on_to_its_next_state_and_ends_with_the_last_clip() {
    let (mut stage, heroine) = heroine();
    let chain = json_object! {"states": json_object! {
        "Rolling": json_object! {"on_finish": "GetUpBack"},
    }};
    stage.patch_graph(BLEND_SPACE_GRAPH, &chain);
    stage.ticks(4);
    ask(&mut stage, heroine, ROLL);
    let mut played = Vec::new();
    for _ in 0..600 {
        stage.ticks(1);
        let montage = stage.montage(heroine);
        if played.last() != Some(&montage) {
            played.push(montage);
        }
        if montage.is_none() {
            break;
        }
    }
    assert_eq!(played, [Some(ROLL), Some("GetUpBack"), None]);
    stage.ticks(1);
    assert_eq!(stage.run(heroine).active_state, Posture::Grounded);
}

#[test]
fn a_montage_whose_clip_did_not_load_still_ends() {
    let (mut stage, heroine) = heroine();
    let missing = json_object! {"states": json_object! {
        "Rolling": json_object! {"clip": "engine://test_graph/missing_clip"},
    }};
    stage.patch_graph(BLEND_SPACE_GRAPH, &missing);
    stage.ticks(4);
    ask(&mut stage, heroine, ROLL);
    let finished = count_events(&mut stage, 10, ["FullBodyFinished:Rolling"]);
    assert_eq!(finished, [1]);
    assert!(stage.montage(heroine).is_none());
}

#[test]
fn an_upper_body_montage_whose_clip_did_not_load_still_ends() {
    let (mut stage, heroine) = heroine();
    let missing = json_object! {"upper_body_layers": json_object! {
        "HitRecoil": json_object! {"clip": "engine://test_graph/missing_clip"},
    }};
    stage.patch_graph(BLEND_SPACE_GRAPH, &missing);
    stage.ticks(4);
    ask_upper_body(&mut stage, heroine, "HitRecoil");
    let finished = count_events(&mut stage, 60, ["UpperBodyFinished:HitRecoil"]);
    assert_eq!(finished, [1]);
    assert!(stage.run(heroine).upper_body_montage.is_none());
}

#[test]
fn a_montage_plays_a_clip_loaded_before_it_and_one_that_the_graph_lacks_is_ignored() {
    let (mut stage, heroine) = heroine();
    stage.ticks(4);
    let clips_alive = |stage: &Stage| stage.assets.inspect()["alive_animations"].as_u64();
    let loaded_before = clips_alive(&stage);
    assert!(loaded_before > Some(0));
    ask(&mut stage, heroine, ROLL);
    stage.ticks(2);
    assert_eq!(stage.montage(heroine), Some(ROLL));
    assert_eq!(clips_alive(&stage), loaded_before);

    ask(&mut stage, heroine, "Roling");
    ask_upper_body(&mut stage, heroine, "HitRecol");
    stage.ticks(1);
    assert_eq!(stage.montage(heroine), Some(ROLL));
    assert!(stage.run(heroine).upper_body_montage.is_none());

    let clip = AnimationClipPath::from_text(format!("{HUMAN}/anim_RunFwd"));
    let player = stage
        .world
        .get_mut::<AnimationGraphPlayer>(heroine)
        .unwrap();
    player.override_clip_path = Some(clip);
    ask(&mut stage, heroine, "Roling");
    stage.ticks(1);
    assert_ne!(stage.montage(heroine), Some("Roling"));

    stage.world.remove::<AnimationGraphPlayer>(heroine);
    stage.world.insert(heroine, AnimationClipPlayer::default());
    ask(&mut stage, heroine, "Landing");
    stage.ticks(1);
    assert_ne!(stage.montage(heroine), Some("Landing"));
}

#[test]
fn a_montage_can_be_a_clip_that_the_graph_does_not_name() {
    let (mut stage, heroine) = heroine();
    stage.ticks(4);
    let clip = AnimationClipPath::from_text(format!("{HUMAN}/anim_HitAdditive"));
    for (slot, event) in [
        (MontageSlot::FullBody, "FullBodyFinished"),
        (MontageSlot::UpperBody, "UpperBodyFinished"),
    ] {
        let target = stage.world.entities().make_ref(heroine);
        let request = AnimationMontageRequest::clip(target, &clip, slot);
        stage.world.send_request(request);
        stage.ticks(3);
        let run = stage.run(heroine);
        let playing = [run.full_body_montage, run.upper_body_montage];
        let montage = StringId::named(clip.as_str());
        assert_eq!(
            playing,
            match slot {
                MontageSlot::FullBody => [montage, None],
                MontageSlot::UpperBody => [None, montage],
            }
        );
        let finished = format!("{event}:{}", clip.as_str());
        assert_eq!(count_events(&mut stage, 240, [&finished]), [1]);
        let run = stage.run(heroine);
        assert_eq!([run.full_body_montage, run.upper_body_montage], [None; 2]);
        assert_eq!(run.active_state, Posture::Grounded);
    }
}

#[test]
fn the_last_montage_of_a_slot_counts_and_the_other_slot_plays_on() {
    let (mut stage, heroine) = heroine();
    stage.ticks(4);
    ask(&mut stage, heroine, "GetUpBack");
    ask_upper_body(&mut stage, heroine, "Wave");
    ask_upper_body(&mut stage, heroine, "HitRecoil");
    ask(&mut stage, heroine, ROLL);
    stage.ticks(2);
    let run = stage.run(heroine);
    assert_eq!(run.full_body_montage, StringId::named(ROLL));
    assert_eq!(run.upper_body_montage, StringId::named("HitRecoil"));

    ask_upper_body(&mut stage, heroine, "");
    stage.ticks(1);
    assert_eq!(stage.montage(heroine), Some(ROLL));
    assert!(stage.run(heroine).upper_body_montage.is_none());
}

#[test]
fn a_montage_in_the_slot_of_the_other_kind_is_told_where_it_belongs() {
    let (mut stage, heroine) = heroine();
    stage.ticks(4);
    for (slot, montage, hint) in [
        (MontageSlot::FullBody, "Wave", "for the slot UpperBody"),
        (MontageSlot::UpperBody, ROLL, "for the slot FullBody"),
    ] {
        ask_in(&mut stage, heroine, slot, montage);
        let ((), lines) = capture(|| stage.ticks(1));
        let is_told = |(_, line): &(_, String)| line.contains(montage) && line.contains(hint);
        assert!(lines.iter().any(is_told), "{lines:?}");
    }
    let run = stage.run(heroine);
    assert_eq!([run.full_body_montage, run.upper_body_montage], [None; 2]);
}

#[test]
fn a_roll_with_root_motion_moves_the_entity_and_leaves_the_hips_above_it() {
    let (mut stage, heroine) = heroine();
    stage.ticks(4);
    ask(&mut stage, heroine, ROLL);
    ticks_with_root_motion(&mut stage, heroine, 48);
    assert!(stage.world.expect::<Transform>(heroine).position.z < -1.2);
    assert!(stage.bone_position(heroine, BoneId::Hips).z.abs() < 0.12);

    stage.ticks(36);
    assert_eq!(stage.run(heroine).active_state, Posture::Grounded);
    assert!(stage.montage(heroine).is_none());
    let player: &AnimationGraphPlayer = stage.world.expect(heroine);
    assert!(player.custom_state_name.is_none());
}

#[test]
fn a_montage_begun_on_the_ground_ends_with_it_and_one_asked_for_in_the_air_plays_there() {
    let (mut stage, heroine) = heroine();
    stage.ticks(4);
    ask(&mut stage, heroine, ROLL);
    stage.ticks(2);
    assert_eq!(stage.montage(heroine), Some(ROLL));
    stage.steer(heroine, |input| {
        input.posture = Posture::Jumping;
        input.on_ground = false;
    });
    stage.ticks(2);
    assert_eq!(stage.run(heroine).active_state, Posture::Jumping);
    assert!(stage.montage(heroine).is_none());

    ask(&mut stage, heroine, ROLL);
    stage.ticks(4);
    assert_eq!(stage.montage(heroine), Some(ROLL));
    assert!(stage.run(heroine).full_body_montage_in_air);
}

#[test]
fn an_upper_body_montage_runs_once_and_can_be_asked_for_again() {
    let (mut stage, heroine) = heroine();
    stage.ticks(4);
    for _ in 0..2 {
        ask_upper_body(&mut stage, heroine, "HitRecoil");
        stage.ticks(3);
        let run = stage.run(heroine);
        assert_eq!(run.upper_body_montage, StringId::named("HitRecoil"));
        assert_eq!(run.target_upper_body_layer, StringId::named("HitRecoil"));
        assert!(run.upper_body_time_sec > 0.02);
        stage.ticks(60);
        let run = stage.run(heroine);
        assert!(run.upper_body_montage.is_none());
        assert_eq!(run.upper_body_time_sec, 0.0);
        let animator: &Animator = stage.world.expect(heroine);
        assert!(animator.upper_body_layer.is_none());
    }
}

#[test]
fn upper_body_layers_move_the_arms_and_the_chest_and_leave_the_feet() {
    let (mut stage, heroine) = heroine();
    stage.ticks(1);
    walk(&mut stage, heroine);
    stage.tick(0.1);
    let shown = |stage: &Stage| {
        let chest = stage.bone_matrix(heroine, BoneId::Chest);
        (
            stage.bone_position(heroine, BoneId::RightFoot),
            stage.bone_position(heroine, BoneId::RightHand),
            extract_rotation(&chest),
        )
    };
    let show_layer_at = |stage: &mut Stage, layer: &str, time_sec: f32| {
        let animator = stage.world.get_mut::<Animator>(heroine).unwrap();
        animator.upper_body_layer = StringId::named(layer);
        animator.upper_body_weight = 1.0;
        stage.tick(0.0);
        assert_eq!(stage.run(heroine).upper_body_time_sec, 0.0);
        let world = &mut stage.world;
        let run = world
            .get_mut_with::<AnimatorRuntime>(&ANIMATION_WRITE, heroine)
            .unwrap();
        run.upper_body_time_sec = time_sec;
        stage.tick(0.0);
    };
    let (foot, hand, chest) = shown(&stage);
    show_layer_at(&mut stage, "Wave", 0.25);
    let (waving_foot, waving_hand, _) = shown(&stage);
    assert!(distance(foot, waving_foot) < 1e-4);
    assert!(distance(hand, waving_hand) > 0.15);

    show_layer_at(&mut stage, "HitRecoil", 0.12);
    let (hit_foot, _, hit_chest) = shown(&stage);
    assert!(distance(foot, hit_foot) < 1e-4);
    assert!(chest.dot(hit_chest).abs() < 0.999);
}

fn hang_on(stage: &mut Stage, parent: EntityId, height_m: f64, socket: &str) -> EntityId {
    let child = stage.world.spawn("Hung");
    let transform = Transform {
        position: WorldPosition::new(0.0, height_m, 0.0),
        ..Transform::default()
    };
    stage.world.insert(child, transform);
    let parent = stage.world.entities().make_ref(parent);
    stage.world.insert(
        child,
        ChildOf {
            parent: Some(parent),
        },
    );
    if !socket.is_empty() {
        let socket_name = StringId::new(socket);
        stage.world.insert(
            child,
            BoneSocket {
                socket_name: Some(socket_name),
            },
        );
    }
    child
}

#[test]
fn a_walking_character_sends_footsteps_and_carries_what_hangs_on_its_sockets_and_joints() {
    let (mut stage, heroine) = heroine();
    stage.ticks(1);
    walk(&mut stage, heroine);
    let baton = hang_on(&mut stage, heroine, 0.1, "RightHandSocket");
    let tip = hang_on(&mut stage, baton, 0.2, "");
    let hips_joint = stage.avatar(heroine).bone(BoneId::Hips).joint_name.clone();
    let on_joint = hang_on(&mut stage, heroine, 0.0, &hips_joint);

    let steps = count_events(&mut stage, 90, ["FootstepLeft", "FootstepRight"]);
    assert!(steps[0] > 0 && steps[1] > 0);
    let world = &stage.world;
    let global = |entity| world.expect::<GlobalTransform>(entity);
    for hung in [baton, on_joint] {
        assert!(world.expect::<BoneSocketRuntime>(hung).found);
    }
    assert!(global(on_joint).position.y > 0.5);
    assert!(global(baton).position.y > 0.6);
    assert_eq!(world.expect::<Transform>(baton).position.y, 0.1);
    let tip_offset = global(tip).position.offset_from(global(baton).position);
    let expected = global(baton).rotation * (global(baton).scale * Vec3::new(0.0, 0.2, 0.0));
    assert!(distance(tip_offset.as_vec3(), expected) < 1e-4);
}

#[test]
fn a_socket_name_that_the_skeleton_lacks_is_reported_once() {
    let (mut stage, heroine) = heroine();
    let sword = hang_on(&mut stage, heroine, 0.0, "RigthHandSocket");
    let ((), logs) = capture(|| stage.ticks(6));
    let about_it = logs
        .iter()
        .filter(|(_, text)| text.contains("RigthHandSocket"));
    assert_eq!(about_it.count(), 1, "{logs:?}");
    assert!(!stage.world.expect::<BoneSocketRuntime>(sword).found);
}

const TURN: &str = "engine://made/anim_Turn";

fn play_with_root_motion(stage: &mut Stage, entity: EntityId, clip: AnimationClip) {
    stage.add_made(TURN, clip);
    let player = AnimationClipPlayer {
        clip_asset_path: Some(AnimationClipPath::from_text(TURN)),
        looping: false,
        extract_root_motion: true,
    };
    stage.world.insert(entity, player);
}
fn forward(stage: &Stage, entity: EntityId) -> Vec3 {
    stage.world.expect::<Transform>(entity).rotation * Vec3::NEG_Z
}

#[test]
fn a_clip_that_turns_the_hips_turns_the_entity_also_under_a_scaled_armature() {
    let upright = Quat::from_axis_angle(Vec3::X, FRAC_PI_2);
    let mut armature = skeleton(&[
        ("ArmatureRoot", None, Vec3::ZERO),
        ("Pelvis", Some(0), Vec3::new(0.0, 0.0, 94.0)),
    ]);
    armature.joints[0] = Joint {
        bind_rotation: upright.inverse(),
        bind_scale: Vec3::splat(0.01),
        ..armature.joints[0].clone()
    };
    armature.joints[1].bind_rotation = upright;
    let scaled = MadeCharacter {
        name: "scaled",
        avatar: Some(avatar_of(&armature, &[(BoneId::Hips, 1)])),
        skeleton: armature,
    };
    let mut stage = Stage::new();
    let entity = stage.spawn_made(&scaled);
    let end = (upright * Quat::from_axis_angle(Vec3::Y, FRAC_PI_2)).normalize();
    let turn = rotation_clip(1, &[(0.0, upright), (1.0, end)]);
    play_with_root_motion(&mut stage, entity, turn);
    ticks_with_root_motion(&mut stage, entity, 62);

    assert!(distance(forward(&stage, entity), Vec3::new(-1.0, 0.0, 0.0)) < 0.08);
    let shown = stage.model_matrices(entity);
    assert_near(shown[1].w_axis.y, 0.94, 0.02);
    let hips_as_at_the_start = extract_rotation(&shown[0]) * upright;
    let hips = extract_rotation(&shown[1]);
    assert_near(hips.dot(hips_as_at_the_start).abs(), 1.0, 1e-3);

    stage.world.remove::<AnimationClipPlayer>(entity);
    stage.world.insert(entity, AnimationGraphPlayer::default());
    let lowered = FootPlacementRuntime {
        pelvis_height_offset_m: -0.2,
        ..FootPlacementRuntime::default()
    };
    stage.world.insert_with(&GAMEPLAY_WRITE, entity, lowered);
    stage.ticks(2);
    assert_near(stage.model_matrices(entity)[1].w_axis.y, 0.74, 0.02);
}

#[test]
fn root_motion_walks_where_the_clip_turned_to_and_starts_over_for_a_new_avatar() {
    let turned = Quat::from_axis_angle(Vec3::Y, FRAC_PI_2);
    let keys = [(0.0, Quat::IDENTITY), (0.5, turned), (1.0, turned)];
    let mut turn_then_walk = rotation_clip(0, &keys);
    turn_then_walk.channels.push(AnimationChannelRecord {
        target_joint_index: 0,
        target_property: TargetProperty::Translation,
        interpolation: Interpolation::Linear,
        sample_count: 3,
        first_value_index: turn_then_walk.keyframe_values.len() as u32,
        ..AnimationChannelRecord::default()
    });
    let steps = [[0.0, 0.94, 0.0], [0.0, 0.94, 0.0], [-1.0, 0.94, 0.0]];
    turn_then_walk.keyframe_values.extend(steps.as_flattened());

    let hips = skeleton(&[("Hips", None, Vec3::new(0.0, 0.94, 0.0))]);
    let walker = MadeCharacter {
        name: "walker",
        avatar: Some(avatar_of(&hips, &[(BoneId::Hips, 0)])),
        skeleton: hips,
    };
    let mut stage = Stage::new();
    let entity = stage.spawn_made(&walker);
    let start = WorldPosition::new(30.0, 0.0, 30.0);
    stage.place(entity, start, 0.0);
    play_with_root_motion(&mut stage, entity, turn_then_walk);
    ticks_with_root_motion(&mut stage, entity, 75);
    let position = |stage: &Stage| stage.world.expect::<Transform>(entity).position;
    let moved = |stage: &Stage, from| position(stage).offset_from(from).as_vec3();
    let left = Vec3::new(-1.0, 0.0, 0.0);
    assert!(distance(forward(&stage, entity), left) < 0.05);
    assert!(distance(moved(&stage, start), left) < 0.06);

    let mut turned_avatar: Avatar = walker.avatar.clone().unwrap();
    turned_avatar.skeleton_path = "engine://made/walker/skeleton".to_owned();
    let hips = &mut turned_avatar.bones[BoneId::Hips as usize];
    hips.bind_model_rotation = turned;
    hips.t_pose_model_rotation = turned;
    let path = "engine://made/walker/avatar_turned";
    stage.assets.add_made_avatar(path, turned_avatar);
    let mesh = stage.world.get_mut::<SkinnedMesh>(entity).unwrap();
    mesh.avatar_asset_path = Some(AvatarPath::from_text(path));
    let world = &mut stage.world;
    let run = world
        .get_mut_with::<AnimatorRuntime>(&ANIMATION_WRITE, entity)
        .unwrap();
    run.current_time_sec = 0.0;
    let start = position(&stage);
    ticks_with_root_motion(&mut stage, entity, 75);
    let back = Vec3::new(0.0, 0.0, 1.0);
    assert!(distance(forward(&stage, entity), back) < 0.05);
    assert!(distance(moved(&stage, start), back) < 0.06);
}

/// The entity takes a step of its root motion one tick later than the pose that belongs to it.
#[test]
fn the_shown_body_is_where_its_clip_has_it_before_the_entity_took_the_step() {
    let hips = skeleton(&[("Hips", None, Vec3::new(0.0, 0.94, 0.0))]);
    let walker = MadeCharacter {
        name: "walker",
        avatar: Some(avatar_of(&hips, &[(BoneId::Hips, 0)])),
        skeleton: hips,
    };
    let walk = AnimationClip {
        duration_sec: 1.0,
        keyframe_times: vec![0.0, 1.0],
        keyframe_values: vec![0.0, 0.94, 0.0, 0.0, 0.94, -3.0],
        channels: vec![AnimationChannelRecord {
            target_joint_index: 0,
            target_property: TargetProperty::Translation,
            interpolation: Interpolation::Linear,
            sample_count: 2,
            ..AnimationChannelRecord::default()
        }],
        ..AnimationClip::default()
    };
    let mut stage = Stage::new();
    let entity = stage.spawn_made(&walker);
    let start = WorldPosition::new(30.0, 0.0, 30.0);
    stage.place(entity, start, 0.0);
    play_with_root_motion(&mut stage, entity, walk);
    for _ in 0..40 {
        let stands = stage.world.expect::<Transform>(entity).position;
        ticks_with_root_motion(&mut stage, entity, 1);
        let shown = stands.offset_from(start).as_vec3() + stage.bone_position(entity, BoneId::Hips);
        assert_near(shown.z, -3.0 * stage.run(entity).current_time_sec, 0.002);
    }
}

#[test]
fn a_body_that_gets_up_neither_hovers_nor_sinks_into_the_ground() {
    for (state, model) in [
        ("GetUpFront", HUMAN),
        ("GetUpBack", HUMAN),
        ("GetUpFront", VROID),
    ] {
        let mut stage = Stage::new();
        let fallen = stage.spawn_with_graph("Fallen", model, BLEND_SPACE_GRAPH);
        stage.ticks(4);
        ask(&mut stage, fallen, state);
        ticks_with_root_motion(&mut stage, fallen, 30);
        for _ in 30..120 {
            ticks_with_root_motion(&mut stage, fallen, 1);
            assert_eq!(stage.montage(fallen), Some(state));
            let joints = stage.model_matrices(fallen).iter().skip(1);
            let lowest_m = joints
                .map(|joint| joint.w_axis.y)
                .fold(f32::INFINITY, f32::min);
            assert!(
                (-0.04..0.1).contains(&lowest_m),
                "{state} of {model}: {lowest_m} m"
            );
        }
    }
}

#[test]
fn dropping_what_can_be_made_again_keeps_the_pose() {
    let shown_after_a_drop = |drops: bool| {
        let (mut stage, heroine) = heroine();
        stage.ticks(12);
        ask(&mut stage, heroine, ROLL);
        stage.ticks(5);
        if drops {
            stage.drop_caches();
        }
        stage.ticks(20);
        stage.model_matrices(heroine).to_vec()
    };
    let (kept, dropped) = (shown_after_a_drop(false), shown_after_a_drop(true));
    assert_eq!(kept.len(), dropped.len());
    for (kept, dropped) in kept.iter().zip(&dropped) {
        assert!(kept.abs_diff_eq(*dropped, 1e-4));
    }
}

#[test]
fn a_character_shows_its_state_and_saves_only_its_settings() {
    let (mut stage, heroine) = heroine();
    stage.ticks(4);
    let components = |filter| {
        let entity = stage.world.entity_to_json(heroine, filter);
        entity["components"].clone()
    };
    let (saved, all) = (components(FieldFilter::Saved), components(FieldFilter::All));
    assert!(saved["AnimationGraphPlayer"].contains("graph"));
    assert!(all.contains("AnimatorRuntime"));
    assert!(!saved.contains("AnimatorRuntime"));

    let engine: &AnimationEngine = stage.world.service().unwrap();
    let shown: Json = engine.inspect_entity(&stage.world, heroine);
    assert_eq!(shown["active_state"].as_str(), Some("Grounded"));
    for key in [
        "blend_space_2d",
        "avatar",
        "retarget_bindings",
        "active_morphs",
        "ik_state",
    ] {
        assert!(shown.contains(key), "{key}");
    }
}

#[test]
fn a_graph_can_be_changed_while_it_plays() {
    let (mut stage, _) = heroine();
    stage.ticks(1);
    let soft = json_object! {"upper_body_layers": json_object! {
        "Wave": json_object! {"chest_feather": 0.95},
    }};
    stage.patch_graph(BLEND_SPACE_GRAPH, &soft);
    let graph = stage.graph(BLEND_SPACE_GRAPH);
    let wave = &graph.upper_body_layers[&StringId::new("Wave")];
    assert_near(wave.chest_feather_weight, 0.95, 1e-6);
    stage.tick(TICK_SEC);
}

#[test]
fn a_clip_plays_on_when_a_montage_ends_that_never_ran() {
    let mut stage = Stage::new();
    let entity = stage.spawn_with_graph("Extra", HUMAN, BLEND_SPACE_GRAPH);
    stage.world.remove::<AnimationGraphPlayer>(entity);
    stage.ticks(10);
    let run = stage.world.expect::<AnimatorRuntime>(entity);
    let played_sec = run.state_local_time_sec;
    ask(&mut stage, entity, "");
    let ((), lines) = capture(|| stage.ticks(1));
    let run = stage.world.expect::<AnimatorRuntime>(entity);
    assert!(run.state_local_time_sec > played_sec);
    assert!(lines[0].1.contains("plays no animation graph"), "{lines:?}");
}

#[test]
fn a_graph_player_without_a_graph_is_told_of_once() {
    let (mut stage, heroine) = heroine();
    let player = AnimationGraphPlayer::default();
    let ((), logged) = capture(|| {
        stage.world.insert(heroine, player);
        stage.ticks(3);
    });
    let warnings: Vec<_> = logged.iter().map(|(_, text)| text.as_str()).collect();
    assert_eq!(
        warnings,
        ["Animation graph: a component names no file, so it does nothing"]
    );
}

#[test]
fn a_ragdoll_keeps_the_scale_of_its_armature() {
    let mut stage = Stage::without_content();
    let mut centimeters = skeleton(&[
        ("Armature", None, Vec3::ZERO),
        ("Hips", Some(0), Vec3::new(0.0, 94.0, 0.0)),
        ("LeftThigh", Some(1), Vec3::new(-10.0, 0.0, 0.0)),
    ]);
    centimeters.joints[0].bind_scale = Vec3::splat(0.01);
    let faller = stage.spawn_made(&MadeCharacter {
        name: "centimeter_faller",
        skeleton: centimeters,
        avatar: None,
    });
    stage.steer(faller, |input| input.posture = Posture::Grounded);
    stage.ticks(3);
    let size_of = |stage: &Stage, joint: usize| {
        stage.model_matrices(faller)[joint]
            .x_axis
            .truncate()
            .length()
    };
    assert_near(size_of(&stage, 1), 0.01, 1e-4);

    for _ in 0..3 {
        let target = stage.world.entities().make_ref(faller);
        stage.world.send_request(AnimationRagdollPoseRequest {
            target,
            limbs: vec![RagdollLimbPose {
                joint: 1,
                position: WorldPosition::new(0.0, 0.94, 0.0),
                rotation: Quat::IDENTITY,
            }],
        });
        stage.steer(faller, |input| input.posture = Posture::Ragdoll);
        stage.ticks(1);
    }
    assert_near(size_of(&stage, 1), 0.01, 1e-4);
    assert_near(size_of(&stage, 2), 0.01, 1e-4);
}

#[test]
fn ending_a_montage_that_does_not_run_leaves_the_state_alone() {
    let mut stage = Stage::new();
    let hero = stage.spawn_with_graph("Hero", HUMAN, BLEND_SPACE_GRAPH);
    let player = AnimationGraphPlayer {
        graph: Some(AnimationGraphPath::from_text(BLEND_SPACE_GRAPH)),
        custom_state_name: Some(StringId::new("GetUpBack")),
        ..AnimationGraphPlayer::default()
    };
    stage.world.insert(hero, player);
    stage.ticks(30);
    let played_sec = stage.run(hero).state_local_time_sec;
    assert!(played_sec > 0.4, "setup: {played_sec} s");
    ask(&mut stage, hero, "");
    stage.ticks(1);
    let now_sec = stage.run(hero).state_local_time_sec;
    assert!(now_sec > played_sec, "from {played_sec} s to {now_sec} s");
}

/// A clip that moves joint 0 in a straight line.
fn moving_clip(from: Vec3, to: Vec3, duration_sec: f32) -> AnimationClip {
    AnimationClip {
        duration_sec,
        keyframe_times: vec![0.0, duration_sec],
        keyframe_values: vec![from.x, from.y, from.z, to.x, to.y, to.z],
        channels: vec![AnimationChannelRecord {
            target_joint_index: 0,
            target_property: TargetProperty::Translation,
            interpolation: Interpolation::Linear,
            sample_count: 2,
            value_arity: 3,
            ..AnimationChannelRecord::default()
        }],
        ..AnimationClip::default()
    }
}

const MADE_GRAPH: &str = "engine://made/graph.animgraph.json";

/// A character of one joint, the hips, that plays a graph made here.
fn spawn_with_made_graph(stage: &mut Stage, graph: &Json) -> EntityId {
    stage.engine().graphs.set_json(MADE_GRAPH, graph).unwrap();
    let hips = skeleton(&[("Hips", None, Vec3::new(0.0, 0.94, 0.0))]);
    let entity = stage.spawn_made(&MadeCharacter {
        name: "one_joint",
        avatar: Some(avatar_of(&hips, &[(BoneId::Hips, 0)])),
        skeleton: hips,
    });
    let player = AnimationGraphPlayer {
        graph: Some(AnimationGraphPath::from_text(MADE_GRAPH)),
        ..AnimationGraphPlayer::default()
    };
    stage.world.insert(entity, player);
    entity
}

#[test]
fn an_air_clip_does_not_change_the_root_motion_of_its_state() {
    const LEAP: &str = "engine://made/anim_Leap";
    const AIR: &str = "engine://made/anim_Air";
    let mut stage = Stage::without_content();
    let standing = Vec3::new(0.0, 0.94, 0.0);
    let ahead = Vec3::new(0.0, 0.94, -1.0);
    stage.add_made(LEAP, moving_clip(standing, ahead, 1.0));
    stage.add_made(AIR, moving_clip(standing, standing, 1.0));
    let graph = json_object! {"states": json_object! {"Jumping": json_object! {
        "clip": LEAP, "extract_root_motion": true, "air_clip": AIR, "air_blend_sec": 0.1,
    }}};
    let entity = spawn_with_made_graph(&mut stage, &graph);
    stage.ticks(2);
    stage.steer(entity, |input| {
        input.posture = Posture::Jumping;
        input.on_ground = false;
    });
    let mut moved_z_m = 0.0;
    for _ in 0..70 {
        stage.ticks(1);
        let step = stage.run(entity).pending_root_motion.entity_step;
        moved_z_m += step.unwrap_or_default().translation_m.z;
    }
    assert_eq!(stage.run(entity).active_state, Posture::Jumping, "setup");
    // The clip goes one meter ahead, -z.
    assert!((moved_z_m + 1.0).abs() < 0.2, "{moved_z_m} m");
}
