use plana_anim::components::{
    AnimationGraphPlayer, Animator, Expression, FootPlacementRuntime, Posture, SkinnedMesh,
};
use plana_anim::engine::AnimationEngine;
use plana_anim::locomotion_adjustment::FootLock;
use plana_anim::pose::bind_pose;
use plana_anim::shown_pose::ShownPoses;
use plana_asset::humanoid::BoneId;
use plana_asset::skeleton::Joint;
use plana_core::angle::Radians;
use plana_core::asset_path::{AnimationClipPath, AnimationGraphPath, AvatarPath, SkeletonPath};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::logging::capture;
use plana_core::math::{Mat4, Vec2, Vec3, WorldPosition};
use plana_core::string_id::StringId;
use plana_world::components::{GAMEPLAY_WRITE, Transform};
use plana_world::entity::EntityId;

use crate::mannequin::Mannequin;
use crate::stage::{
    BLEND_SPACE_GRAPH, HUMAN, MOTION_MATCHING_GRAPH, MadeCharacter, Stage, VROID, avatar_of,
};
use crate::{
    HIPS, LEFT_FOOT, LEFT_TOES, RIGHT_FOOT, RIGHT_TOES, TICK_SEC, assert_near, distance,
    leg_skeleton, model_matrices, position, skeleton,
};

const WALK_MPS: f32 = 1.6;

#[test]
fn a_change_of_state_does_not_pop_and_the_feet_of_a_walk_are_locked() {
    let walk_then_jump = |transition_half_life_sec| {
        let mut mannequin = Mannequin::new();
        let at_once = json_object! {"states": json_object! {
            "Jumping": json_object! {"enter_half_life_sec": 0.0},
        }};
        mannequin.stage.patch_graph(BLEND_SPACE_GRAPH, &at_once);
        let animator = Animator {
            transition_half_life_sec,
            ..Animator::default()
        };
        mannequin.stage.world.insert(mannequin.entity, animator);
        let mut has_locked = false;
        for _ in 0..40 {
            mannequin.walk_on(WALK_MPS);
            mannequin.stage.ticks(1);
            let locomotion = &mannequin.run().locomotion;
            has_locked |= locomotion.feet.iter().any(FootLock::is_locked);
        }
        let before = mannequin.stage.model_matrices(mannequin.entity).to_vec();
        mannequin.take_posture(Posture::Jumping);
        mannequin.walk_on(WALK_MPS);
        mannequin.stage.ticks(1);
        let after = mannequin.stage.model_matrices(mannequin.entity).to_vec();
        let steps = after.iter().zip(&before);
        let largest_step_m = steps
            .map(|(after, before)| distance(after.w_axis.truncate(), before.w_axis.truncate()))
            .fold(0.0, f32::max);
        (largest_step_m, has_locked, after)
    };
    let (snap_m, ..) = walk_then_jump(0.0);
    assert!(snap_m > 0.02);
    let half_life_sec = Animator::default().transition_half_life_sec;
    let (step_m, has_locked, shown) = walk_then_jump(half_life_sec);
    assert!(step_m < snap_m * 0.5);
    assert!(has_locked);
    let (.., shown_again): (_, _, Vec<Mat4>) = walk_then_jump(half_life_sec);
    assert_eq!(shown, shown_again);
}

fn place_feet(mannequin: &mut Mannequin, feet: FootPlacementRuntime) {
    let world = &mut mannequin.stage.world;
    world.insert_with(&GAMEPLAY_WRITE, mannequin.entity, feet);
}

#[test]
fn foot_placement_on_flat_ground_leaves_the_feet_where_the_clip_puts_them() {
    let walk = |places_feet: bool| {
        let mut mannequin = Mannequin::new();
        mannequin.steer(|input| {
            input.local_move_velocity_xz_mps.y = -WALK_MPS;
            input.locomotion_speed_mps = WALK_MPS;
        });
        let mut feet: Vec<[Vec3; 2]> = Vec::new();
        for _ in 0..60 {
            if let (true, Some(last)) = (places_feet, feet.last()) {
                let [left, right] = last.map(|foot| Vec3::new(foot.x, 0.0, foot.z));
                let on_ground = FootPlacementRuntime {
                    active: true,
                    weight: 0.8,
                    left_foot_ground_model_m: left,
                    right_foot_ground_model_m: right,
                    ..FootPlacementRuntime::default()
                };
                place_feet(&mut mannequin, on_ground);
            }
            mannequin.stage.ticks(1);
            feet.push([BoneId::LeftFoot, BoneId::RightFoot].map(|foot| mannequin.bone(foot)));
        }
        feet
    };
    let (clip, placed) = (walk(false), walk(true));
    for (clip, placed) in clip.as_flattened().iter().zip(placed.as_flattened()) {
        let drag = *placed - *clip;
        assert!(drag.x.hypot(drag.z) < 0.02, "{drag:?}");
    }
}

struct Fall {
    hips_m: Vec<f32>,
    hand_moves_m: f32,
}

fn fall_then_land(places_feet: bool, upper_body_half_life_sec: f32) -> Fall {
    const JUMP_TICK: u8 = 30;
    const LAND_TICK: u8 = 50;
    const FALL_SPEED_MPS: f64 = 5.0;
    let mut mannequin = Mannequin::with_graph(MOTION_MATCHING_GRAPH);
    let patch = json_object! {
        "motion_matching": json_object! {
            "upper_body_pose_jump_half_life_sec": upper_body_half_life_sec,
        },
        "states": json_object! {"Jumping": json_object! {"enter_half_life_sec": 0.03}},
    };
    mannequin.stage.patch_graph(MOTION_MATCHING_GRAPH, &patch);
    if places_feet {
        let on_ground = FootPlacementRuntime {
            active: true,
            weight: 1.0,
            ..FootPlacementRuntime::default()
        };
        place_feet(&mut mannequin, on_ground);
    }
    let mut fall = Fall {
        hips_m: Vec::new(),
        hand_moves_m: 0.0,
    };
    let mut hand_before = Vec3::ZERO;
    for tick in 0..LAND_TICK + 10 {
        let in_air = (JUMP_TICK..LAND_TICK).contains(&tick);
        let ticks_left = f64::from(LAND_TICK.saturating_sub(tick));
        let height_m = if in_air {
            FALL_SPEED_MPS * ticks_left / 60.0
        } else {
            0.0
        };
        let position = WorldPosition::new(0.0, height_m, 0.0);
        mannequin.stage.place(mannequin.entity, position, 0.0);
        mannequin.take_posture(if in_air {
            Posture::Jumping
        } else {
            Posture::Grounded
        });
        mannequin.stage.ticks(1);
        fall.hips_m.push(mannequin.bone(BoneId::Hips).y);
        let hand = mannequin.bone(BoneId::LeftHand) - mannequin.bone(BoneId::LeftUpperArm);
        if tick + 1 == JUMP_TICK {
            hand_before = hand;
        } else if tick == JUMP_TICK + 3 {
            fall.hand_moves_m = distance(hand, hand_before);
        }
    }
    fall
}

#[test]
fn a_fall_is_not_taken_for_a_step_down_on_landing() {
    let (plain, placed) = (fall_then_land(false, 0.0), fall_then_land(true, 0.0));
    for (tick, (plain, placed)) in plain.hips_m.iter().zip(&placed.hips_m).enumerate() {
        assert!(
            (placed - plain).abs() < 5e-3,
            "tick {tick}: {placed} and {plain}"
        );
    }
}

#[test]
fn a_fast_fall_ends_in_the_hard_landing_that_fits_speed_and_fall() {
    let landed_as = |fall_speed_mps: f32, speed_mps: f32| {
        let mut mannequin = Mannequin::with_graph(MOTION_MATCHING_GRAPH);
        let hard = |state: &str, fall_mps: f32, speed_mps: f32| {
            json_object! {
                "state": state, "min_fall_speed_mps": fall_mps, "min_speed_mps": speed_mps,
            }
        };
        let landings = Json::Array(vec![hard("GetUpBack", 8.0, 0.0), hard("Rolling", 8.0, 2.5)]);
        let patch = json_object! {
            "states": json_object! {"Jumping": json_object! {"hard_landings": landings}},
        };
        (mannequin.stage).patch_graph(MOTION_MATCHING_GRAPH, &patch);
        for height_ticks in (0..20_u8).rev() {
            let height_m = fall_speed_mps * TICK_SEC * f32::from(height_ticks);
            mannequin.rise_to(height_m.into());
            mannequin.walk_on(speed_mps);
            mannequin.take_posture(if height_ticks > 0 {
                Posture::Jumping
            } else {
                Posture::Grounded
            });
            mannequin.stage.ticks(1);
        }
        mannequin.stage.montage(mannequin.entity)
    };
    assert_eq!(landed_as(6.0, 3.0), None);
    assert_eq!(landed_as(10.0, 1.0), Some("GetUpBack"));
    assert_eq!(landed_as(10.0, 3.0), Some("Rolling"));
}

#[test]
fn slow_arms_also_stay_slow_when_a_state_starts() {
    let fast_m = fall_then_land(false, 0.0).hand_moves_m;
    let slow_m = fall_then_land(false, 0.4).hand_moves_m;
    assert!(fast_m > 0.05);
    assert!(slow_m < fast_m * 0.8);
}

#[test]
fn a_sudden_change_of_speed_moves_the_blend_space_over_a_few_ticks() {
    let mut mannequin = Mannequin::new();
    let graph = mannequin.stage.graph(BLEND_SPACE_GRAPH);
    assert!(graph.blend_weight_half_life_sec > 0.0);
    let mut weights_at = |speed_mps: f32| {
        mannequin.steer(|input| {
            input.local_move_velocity_xz_mps.y = -speed_mps;
            input.locomotion_speed_mps = speed_mps;
        });
        mannequin.stage.ticks(1);
        mannequin.run().blend_weights.clone()
    };
    let strongest = |weights: &[f32]| {
        let indices = 0..weights.len();
        indices
            .max_by(|a, b| weights[*a].total_cmp(&weights[*b]))
            .unwrap()
    };
    let walking = weights_at(WALK_MPS);
    let mut previous = walking.clone();
    let mut largest_step = 0.0_f32;
    for _ in 0..60 {
        let weights = weights_at(4.0);
        assert_near(weights.iter().sum(), 1.0, 1e-3);
        for (weight, previous) in weights.iter().zip(&previous) {
            largest_step = largest_step.max((weight - previous).abs());
        }
        previous = weights;
    }
    assert!((0.01..0.15).contains(&largest_step), "{largest_step}");
    let running = strongest(&previous);
    assert!(previous[running] > 0.99);
    assert_ne!(running, strongest(&walking));
}

#[test]
fn a_character_with_thick_soles_swings_its_feet_clear_of_the_floor() {
    const SOLE_M: f32 = 0.05;
    const RUN_MPS: f32 = 4.0;
    let mut legs = leg_skeleton();
    legs.joints[HIPS as usize].bind_translation.y += SOLE_M;
    for (name, foot) in [("LeftToes", LEFT_FOOT), ("RightToes", RIGHT_FOOT)] {
        legs.joints.push(Joint {
            name: name.to_owned(),
            parent: Some(foot),
            bind_translation: Vec3::new(0.0, -0.07, -0.13),
            ..Joint::default()
        });
    }
    let standing = model_matrices(&legs, &bind_pose(&legs));
    let mut stage = Stage::without_content();
    let entity = stage.spawn_made(&MadeCharacter {
        name: "thick_soles",
        avatar: Some(avatar_of(
            &legs,
            &[
                (BoneId::LeftToes, LEFT_TOES),
                (BoneId::RightToes, RIGHT_TOES),
            ],
        )),
        skeleton: legs,
    });
    stage.world.insert(entity, AnimationGraphPlayer::default());
    for tick in 0..30_u8 {
        let z = f64::from(-RUN_MPS * TICK_SEC * f32::from(tick));
        stage.place(entity, WorldPosition::new(0.0, 0.0, z), 0.0);
        stage.ticks(1);
    }
    for toes in [LEFT_TOES, RIGHT_TOES] {
        let height_m = position(stage.model_matrices(entity), toes).y;
        assert!(height_m > position(&standing, toes).y + 0.03);
    }
}

#[test]
fn a_marked_teleport_is_no_motion_however_short_it_is() {
    for distance_m in [0.5, 0.9, 500.0] {
        let mut stage = Stage::without_content();
        let entity = stage.spawn_made(&MadeCharacter {
            name: "teleported",
            skeleton: skeleton(&[("Hips", None, Vec3::ZERO)]),
            avatar: None,
        });
        stage.world.insert(entity, AnimationGraphPlayer::default());
        stage.ticks(3);
        let mut moved = stage.world.expect::<Transform>(entity).clone();
        moved.position.x = distance_m;
        moved.mark_teleported();
        stage.world.insert(entity, moved);
        stage.ticks(1);
        let velocity_mps = stage.run(entity).locomotion.last_velocity_mps;
        assert_eq!(
            velocity_mps.unwrap_or_default(),
            Vec3::ZERO,
            "{distance_m} m"
        );
    }
}

#[test]
fn names_that_the_graph_lacks_are_reported_once_and_an_override_clip_plays() {
    let mut mannequin = Mannequin::new();
    mannequin.stage.ticks(1);
    let entity = mannequin.entity;
    let world = &mut mannequin.stage.world;
    let state = StringId::new("RunOverride");
    world
        .get_mut::<AnimationGraphPlayer>(entity)
        .unwrap()
        .custom_state_name = Some(state);
    let layer = StringId::new("aim_rifel");
    world.get_mut::<Animator>(entity).unwrap().upper_body_layer = Some(layer);
    let ((), logs) = capture(|| mannequin.stage.ticks(2));
    for name in [
        "custom_state_name 'RunOverride'",
        "upper_body_layer 'aim_rifel'",
    ] {
        let about_it = |text: &&String| text.contains(name) && text.contains(BLEND_SPACE_GRAPH);
        let count = logs.iter().map(|(_, text)| text).filter(about_it).count();
        assert_eq!(count, 1, "{name}: {logs:?}");
    }

    let clip = format!("{HUMAN}/anim_RunFwd");
    let world = &mut mannequin.stage.world;
    let player = world.get_mut::<AnimationGraphPlayer>(entity).unwrap();
    player.override_clip_path = Some(AnimationClipPath::from_text(clip.clone()));
    mannequin.stage.ticks(15);
    let world = &mannequin.stage.world;
    let engine: &AnimationEngine = world.service().unwrap();
    let shown = engine.inspect_entity(world, entity);
    assert_eq!(shown["active_clip"].as_str(), Some(clip.as_str()));
}

#[test]
fn eyes_close_and_open_once_in_each_interval() {
    let mut stage = Stage::new();
    let face = stage.spawn_animated("Face", HUMAN);
    let blinking = Expression {
        auto_blink_enabled: true,
        blink_interval_sec: 1.0,
        blink_duration_sec: 0.2,
        ..Expression::default()
    };
    stage.world.remove::<Animator>(face);
    stage.world.insert(face, blinking);
    assert!(stage.world.has::<SkinnedMesh>(face));
    for (step_sec, timer_sec, weight) in
        [(0.05, 0.05, 0.707), (0.25, 0.3, 0.0), (0.75, 0.05, 0.707)]
    {
        stage.tick(step_sec);
        assert_near(stage.run(face).blink_timer_sec, timer_sec, 1e-4);
        let morphs = ShownPoses::of(&stage.world).morph_weights(face);
        let strongest = morphs.iter().map(|morph| morph.weight).fold(0.0, f32::max);
        assert_near(strongest, weight, 0.01);
    }
    stage.tick(TICK_SEC);
}

#[test]
fn a_snapshot_goes_on_the_same_after_the_shared_clips_were_dropped() {
    let mut mannequin = Mannequin::new();
    let walk = |mannequin: &mut Mannequin| {
        for _ in 0..30 {
            mannequin.walk_on(WALK_MPS);
            mannequin.stage.ticks(1);
        }
        let phase = mannequin.run().normalized_phase;
        (
            phase,
            mannequin.stage.model_matrices(mannequin.entity).to_vec(),
        )
    };
    walk(&mut mannequin);
    let start = mannequin.position;
    let snapshot = mannequin.stage.world.capture_snapshot().unwrap();
    let (phase, shown) = walk(&mut mannequin);

    // Loading a scene again drops them, and a rewind then restores a keyframe from before that.
    mannequin.stage.engine().drop_shared_caches();
    mannequin.stage.world.restore_snapshot(&snapshot).unwrap();
    mannequin.position = start;
    let (phase_again, shown_again) = walk(&mut mannequin);
    assert_eq!(phase_again, phase);
    assert_eq!(shown_again, shown);
}

#[test]
fn a_character_that_gets_another_model_goes_on_with_its_skeleton() {
    for graph in [BLEND_SPACE_GRAPH, MOTION_MATCHING_GRAPH] {
        let mut mannequin = Mannequin::new();
        for _ in 0..30 {
            mannequin.walk_on(WALK_MPS);
            mannequin.stage.ticks(1);
        }
        let joint_count = mannequin.stage.model_matrices(mannequin.entity).len();
        let model = SkinnedMesh {
            skeleton_asset_path: Some(SkeletonPath::from_text(format!("{VROID}/skeleton"))),
            avatar_asset_path: Some(AvatarPath::from_text(format!("{VROID}/avatar"))),
        };
        let player = AnimationGraphPlayer {
            graph: Some(AnimationGraphPath::from_text(graph)),
            ..AnimationGraphPlayer::default()
        };
        mannequin.stage.world.insert(mannequin.entity, model);
        mannequin.stage.world.insert(mannequin.entity, player);
        for _ in 0..30 {
            mannequin.walk_on(WALK_MPS);
            mannequin.stage.ticks(1);
        }
        let shown = mannequin.stage.model_matrices(mannequin.entity);
        assert_ne!(shown.len(), joint_count, "{graph}");
        let hips_m = mannequin
            .stage
            .bone_position(mannequin.entity, BoneId::Hips);
        assert!((0.5..1.5).contains(&hips_m.y), "{graph}: {hips_m}");
    }
}

#[test]
fn a_character_whose_first_pose_comes_from_motion_matching_stands_with_its_feet_below_it() {
    for model in [HUMAN, VROID] {
        let mut stage = Stage::new();
        let entity = stage.spawn_with_graph("Newcomer", model, MOTION_MATCHING_GRAPH);
        for _ in 0..60 {
            stage.ticks(1);
        }
        let foot_m = |bone| stage.bone_position(entity, bone);
        let apart_m = distance(foot_m(BoneId::LeftFoot), foot_m(BoneId::RightFoot));
        assert!(apart_m < 0.3, "{model}: {apart_m} m");
    }
}

/// Walks one way while it is asked to go on looking ahead.
pub(crate) fn walk_facing_ahead(
    stage: &mut Stage,
    entity: EntityId,
    velocity: Vec2,
    input_way: Vec2,
) {
    stage.steer(entity, |input| {
        input.local_facing_yaw_rad = Some(Radians(0.0));
        input.local_move_velocity_xz_mps = velocity;
        input.locomotion_speed_mps = velocity.length();
        input.asked_speed_mps = velocity.length();
        input.local_move_input = input_way;
    });
}

#[test]
fn a_character_that_strafes_plays_the_strafe_clip_of_the_blend_space() {
    let mut stage = Stage::new();
    let hero = stage.spawn_with_graph("Hero", HUMAN, BLEND_SPACE_GRAPH);
    let graph = stage.graph(BLEND_SPACE_GRAPH);
    for (clip, way) in [
        ("anim_StrafeRight", Vec2::new(1.0, 0.0)),
        ("anim_WalkBack", Vec2::new(0.0, 1.0)),
    ] {
        let mut samples = graph.locomotion_samples.iter();
        let index = samples
            .position(|sample| sample.clip_path.as_str().ends_with(clip))
            .unwrap();
        let velocity = graph.locomotion_samples[index].velocity;
        walk_facing_ahead(&mut stage, hero, velocity, way);
        stage.ticks(60);
        let weights = &stage.run(hero).blend_weights;
        assert!(weights[index] > 0.8, "{clip}: {weights:?}");
    }
}

#[test]
fn on_a_slope_the_foot_that_stands_keeps_its_place_and_does_not_sink_in() {
    const LEG_ENDS: [[BoneId; 2]; 2] = [
        [BoneId::LeftUpperLeg, BoneId::LeftFoot],
        [BoneId::RightUpperLeg, BoneId::RightFoot],
    ];
    for slope_deg in [0.0_f32, 10.0, 20.0, 30.0] {
        let rise = slope_deg.to_radians().tan();
        let normal = Vec3::new(0.0, 1.0, rise).normalize();
        let mut mannequin = Mannequin::new();
        let mut locked: [Option<Vec3>; 2] = [None; 2];
        let mut locked_ticks = 0;
        for tick in 0..120 {
            // Physics turns the way along the slope, which leaves less of it level.
            mannequin.walk_on(WALK_MPS / (1.0 + rise * rise));
            mannequin.rise_to(-mannequin.position.z * f64::from(rise));
            mannequin
                .stage
                .place(mannequin.entity, mannequin.position, 0.0);
            if tick > 0 {
                let on_ground = |foot| {
                    let foot = mannequin.bone(foot);
                    Vec3::new(foot.x, -foot.z * rise, foot.z)
                };
                let feet = FootPlacementRuntime {
                    active: true,
                    weight: 1.0,
                    left_foot_ground_model_m: on_ground(BoneId::LeftFoot),
                    right_foot_ground_model_m: on_ground(BoneId::RightFoot),
                    left_foot_model_normal: normal,
                    right_foot_model_normal: normal,
                    ..FootPlacementRuntime::default()
                };
                place_feet(&mut mannequin, feet);
            }
            mannequin.stage.ticks(1);
            if tick < 40 {
                continue;
            }
            for (side, toes) in [BoneId::LeftToes, BoneId::RightToes]
                .into_iter()
                .enumerate()
            {
                let ball = mannequin.bone_in_world(toes);
                assert!(
                    ball.y > -ball.z * rise - 0.01,
                    "{slope_deg} deg, tick {tick}"
                );
                let stands = mannequin.run().locomotion.feet[side].is_locked();
                locked[side] = stands.then(|| locked[side].unwrap_or(ball));
                if let Some(place) = locked[side] {
                    locked_ticks += 1;
                    let slip_m = (ball - place).with_y(0.0).length();
                    assert!(slip_m < 0.02, "{slope_deg} deg, tick {tick}: {slip_m}");
                    let [thigh, foot] = LEG_ENDS[side].map(|joint| mannequin.bone(joint));
                    let pushes_off = foot.z > thigh.z + 0.1;
                    let leg_m = (thigh - foot).length();
                    assert!(
                        !pushes_off || leg_m > 0.8,
                        "{slope_deg} deg, tick {tick}: {leg_m}"
                    );
                }
            }
        }
        assert!(locked_ticks > 60, "{slope_deg} deg: {locked_ticks}");
    }
}

/// How often a foot is put down in two seconds of walking, when the ground under it leans sideways by so much.
fn feet_put_down(lean_of: impl Fn(u32) -> f32) -> u32 {
    let mut mannequin = Mannequin::new();
    let mut stood = [false; 2];
    let mut put_down = 0;
    for tick in 0..120 {
        mannequin.walk_on(WALK_MPS);
        mannequin
            .stage
            .place(mannequin.entity, mannequin.position, 0.0);
        if tick > 0 {
            let normal = Vec3::new(lean_of(tick), 1.0, 0.0).normalize();
            let feet = FootPlacementRuntime {
                active: true,
                weight: 1.0,
                left_foot_ground_model_m: mannequin.bone(BoneId::LeftFoot).with_y(0.0),
                right_foot_ground_model_m: mannequin.bone(BoneId::RightFoot).with_y(0.0),
                left_foot_model_normal: normal,
                right_foot_model_normal: normal,
                ..FootPlacementRuntime::default()
            };
            place_feet(&mut mannequin, feet);
        }
        mannequin.stage.ticks(1);
        for (stood, foot) in stood.iter_mut().zip(&mannequin.run().locomotion.feet) {
            put_down += u32::from(foot.is_locked() && !*stood);
            *stood = foot.is_locked();
        }
    }
    put_down
}

#[test]
fn rough_ground_does_not_shake_a_standing_foot_loose() {
    let rough = |tick: u32| if tick / 3 % 2 == 0 { 0.2 } else { -0.2 };
    assert_eq!(feet_put_down(rough), feet_put_down(|_| 0.0));
}
