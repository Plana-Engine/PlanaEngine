use std::f32::consts::{FRAC_PI_2, PI};

use plana_anim::components::{AnimationNotifyMessage, Posture};
use plana_anim::engine::AnimationEngine;
use plana_anim::motion::MotionMatchingState;
use plana_asset::humanoid::BoneId;
use plana_core::ground_motion::GroundMoveLimits;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{Mat3, Mat4, Vec2, Vec3, wrap_signed_rad, yaw_rad_of};
use plana_core::string_id::StringId;

use crate::mannequin::Mannequin;
use crate::stage::{BASIC_MOTION_MATCHING_GRAPH, HYBRID_GRAPH, MOTION_MATCHING_GRAPH};
use crate::{TICK_SEC, assert_near, distance};

#[derive(Default)]
struct MatchedWalk {
    database_frames: u64,
    state: MotionMatchingState,
    foot_skate_mps: f32,
    footsteps: [u32; 2],
    largest_torso_twist_rad: f32,
    largest_clip_speed_change_mps: f32,
    slowest_clip_mps: f32,
    travel_while_standing_m: f32,
    set_off_after_sec: Option<f32>,
    stops_after_sec: Option<f32>,
    start_blend_ticks: u32,
    straight_blend_ticks: u32,
    stop_blend_ticks: u32,
    last_pose: Vec<Mat4>,
}

const STOP_SEC: f32 = 6.5;

fn walk_speed_mps(time_sec: f32) -> f32 {
    if time_sec < STOP_SEC {
        time_sec.clamp(0.0, 1.0)
    } else {
        ((7.3 - time_sec) / 0.8).max(0.0)
    }
}

/// What `entity_inspect` says of the last search fits together. Returns the frames of the database.
fn check_shown_search(mannequin: &Mannequin) -> u64 {
    let world = &mannequin.stage.world;
    let engine: &AnimationEngine = world.service().unwrap();
    let shown = engine.inspect_entity(world, mannequin.entity);
    let matching = &shown["motion_matching"];
    let search = &matching["last_search"];
    assert!(search["best"]["total"].as_f32() >= Some(0.0));
    let closest = &search["candidates"][0];
    assert_eq!(closest["cost"], search["best"]);
    let situation = search["situation"]["name"].as_str().unwrap();
    let mut situations = closest["situations"].elements().iter();
    assert!(situations.any(|name| name.as_str() == Some(situation)));
    matching["database_frames"].as_u64().unwrap()
}

#[test]
fn the_clips_of_a_character_are_listed_with_how_they_move_it() {
    let mut mannequin = Mannequin::with_graph(MOTION_MATCHING_GRAPH);
    mannequin.stage.ticks(1);
    let world = &mannequin.stage.world;
    let engine: &AnimationEngine = world.service().unwrap();
    let list = |situation| engine.inspect_motion_clips(world, mannequin.entity, situation);
    let (all, stops) = (list("").unwrap(), list("Stop").unwrap());
    assert!(stops.elements().len() < all.elements().len());
    for clip in all.elements() {
        assert!(!clip["clip"].as_str().unwrap().ends_with("Mirror"));
        assert!(clip["length_sec"].as_f32() > Some(0.0), "{clip:?}");
    }
    for stop in stops.elements() {
        let mut names = (stop["situations"].elements().iter())
            .chain(stop["aim_situations"].elements())
            .map(|name| name.as_str());
        assert!(names.any(|name| name == Some("Stop")), "{stop:?}");
    }
    let unknown = list("Sprint").unwrap_err().to_string();
    assert!(unknown.contains("TurnBack"), "{unknown}");

    let mut walks = Mannequin::new();
    walks.stage.ticks(1);
    let engine: &AnimationEngine = walks.stage.world.service().unwrap();
    let none = engine.inspect_motion_clips(&walks.stage.world, walks.entity, "");
    assert!(none.unwrap_err().message.contains("motion_matching"));
}

/// Walks off, straight on, a quarter turn to the left, straight on, and stops.
fn walk(graph: &str, patch: &Json, stand_first_sec: f32) -> MatchedWalk {
    let mut mannequin = Mannequin::with_graph(graph);
    mannequin.stage.patch_graph(graph, patch);
    let ticks = 480 + (stand_first_sec / TICK_SEC).round() as u16;
    let mut walk = MatchedWalk {
        slowest_clip_mps: f32::INFINITY,
        ..MatchedWalk::default()
    };
    let (mut skate_mps, mut skating_ticks) = (0.0, 0.0);
    let mut previous_clip_mps = Vec3::ZERO;
    let mut previous_feet: Option<(usize, [Vec3; 2])> = None;
    let (mut jumps_while_standing, mut jumps_before_stop) = (0, 0);
    for tick in 0..ticks {
        let time_sec = f32::from(tick) * TICK_SEC - stand_first_sec;
        let within = |from_sec, to_sec| time_sec > from_sec && time_sec < to_sec;
        let asks_to_walk = (0.0..STOP_SEC).contains(&time_sec);
        if within(3.0, 4.0) {
            mannequin.yaw_rad += FRAC_PI_2 * TICK_SEC;
        }
        mannequin.walk_on(walk_speed_mps(time_sec));
        mannequin.steer(|input| {
            input.asked_speed_mps = if asks_to_walk { 1.0 } else { 0.0 };
            input.local_move_input = Vec2::new(0.0, -input.asked_speed_mps);
        });
        mannequin.stage.world.clear_messages();
        mannequin.stage.ticks(1);
        for message in mannequin.stage.world.messages::<AnimationNotifyMessage>() {
            for (count, event) in walk
                .footsteps
                .iter_mut()
                .zip(["FootstepLeft", "FootstepRight"])
            {
                *count += u32::from(message.event_name == StringId::new(event));
            }
        }

        let run = mannequin.run();
        let motion = &run.motion_matching;
        if motion.plays_blend_space {
            walk.start_blend_ticks += u32::from(time_sec < 0.25);
            walk.straight_blend_ticks += u32::from(within(2.0, 3.0));
            walk.stop_blend_ticks += u32::from(within(6.6, 7.3));
        }
        if time_sec < 0.0 {
            jumps_while_standing = motion.jump_count;
        } else if motion.jump_count > jumps_while_standing {
            walk.set_off_after_sec.get_or_insert(time_sec);
        }
        if time_sec < STOP_SEC {
            jumps_before_stop = motion.jump_count;
        } else if motion.jump_count > jumps_before_stop {
            walk.stops_after_sec.get_or_insert(time_sec - STOP_SEC);
        }
        let step = run.pending_root_motion.entity_step.unwrap_or_default();
        let clip_mps = step.translation_m / TICK_SEC;
        if time_sec < 0.0 {
            walk.travel_while_standing_m += step.translation_m.length();
        }
        if time_sec > 0.1 {
            let change_mps = distance(clip_mps, previous_clip_mps);
            walk.largest_clip_speed_change_mps = walk.largest_clip_speed_change_mps.max(change_mps);
        }
        if within(1.8, 6.4) {
            walk.slowest_clip_mps = walk.slowest_clip_mps.min(clip_mps.length());
        }
        previous_clip_mps = clip_mps;

        let facing_rad = |bone| {
            let bone = mannequin.stage.bone_matrix(mannequin.entity, bone);
            yaw_rad_of(Mat3::from_mat4(bone) * Vec3::NEG_Z)
        };
        let twist_rad = wrap_signed_rad(facing_rad(BoneId::UpperChest) - facing_rad(BoneId::Hips));
        walk.largest_torso_twist_rad = walk.largest_torso_twist_rad.max(twist_rad.abs());
        let feet = [BoneId::LeftFoot, BoneId::RightFoot].map(|foot| mannequin.bone_in_world(foot));
        let lower = usize::from(feet[0].y >= feet[1].y);
        if let Some((previous_lower, previous)) = previous_feet
            && previous_lower == lower
            && (within(1.8, 2.9) || within(4.8, 6.4))
        {
            let slide = feet[lower] - previous[lower];
            skate_mps += slide.x.hypot(slide.z) / TICK_SEC;
            skating_ticks += 1.0;
        }
        previous_feet = Some((lower, feet));
    }

    let run = mannequin.run();
    assert!(run.trajectory.predicted);
    assert_eq!(
        run.pose_output.recorded_stride_scale.is_some(),
        run.motion_matching.playing.is_some()
    );
    walk.state = run.motion_matching.clone();
    let jumps = walk.state.jump_count + walk.state.source_switch_count;
    assert_eq!(run.pose_output.pose_jump_count, jumps);
    assert!(walk.state.current_frame.is_some() && !walk.state.jump_pending);
    walk.database_frames = check_shown_search(&mannequin);
    walk.foot_skate_mps = skate_mps / skating_ticks;
    walk.last_pose = mannequin.stage.model_matrices(mannequin.entity).to_vec();
    walk
}
fn walk_with(patch: &Json) -> MatchedWalk {
    let patch = json_object! {"motion_matching": patch.clone()};
    walk(BASIC_MOTION_MATCHING_GRAPH, &patch, 0.0)
}
fn walk_as_it_is(graph: &str) -> MatchedWalk {
    walk(graph, &Json::object(), 0.0)
}

#[test]
fn a_matched_walk_turns_and_stops_on_the_path_of_the_capsule() {
    let first = walk_as_it_is(BASIC_MOTION_MATCHING_GRAPH);
    assert!(first.state.playing.is_some());
    assert!(first.database_frames > 3000);
    assert!((2..=50).contains(&first.state.jump_count));
    assert!(first.foot_skate_mps < 0.5, "{}", first.foot_skate_mps);
    let [left, right] = first.footsteps;
    assert!(left >= 3 && right >= 3 && left.abs_diff(right) <= 1);
    let second = walk_as_it_is(BASIC_MOTION_MATCHING_GRAPH);
    assert_eq!(first.last_pose, second.last_pose);
}

#[test]
fn a_capsule_moved_by_its_clip_keeps_its_speed_when_the_clip_changes() {
    let walk = walk_with(&json_object! {"clip_moves_capsule": true});
    assert!(walk.state.jump_count >= 2);
    let change_mps = walk.largest_clip_speed_change_mps;
    assert!(change_mps < 0.2, "{change_mps}");
    assert!(walk.slowest_clip_mps > 0.4, "{}", walk.slowest_clip_mps);
}

#[test]
fn a_start_or_a_stop_does_not_wait_for_the_next_search() {
    let rarely_searches = json_object! {"motion_matching": json_object! {
        "clip_moves_capsule": true, "miss_goal_cost": 100.0, "search_interval_sec": 1.0,
    }};
    let walk = walk(BASIC_MOTION_MATCHING_GRAPH, &rarely_searches, 1.5);
    assert_eq!(walk.travel_while_standing_m, 0.0);
    assert!(walk.set_off_after_sec.unwrap() < 0.1);
    assert!(walk.stops_after_sec.unwrap() < 0.1);
}

fn root_follow() -> Json {
    json_object! {
        "root_follow_half_life_sec": 0.3, "root_yaw_follow_half_life_sec": 0.3, "max_root_offset_m": 0.6,
        "max_root_yaw_offset_deg": 150.0, "root_pull_ratio": 0.25, "predict_from_intent": true,
    }
}

#[test]
fn a_body_that_follows_its_clip_keeps_the_feet_planted() {
    let mut patch = root_follow();
    patch.set("gait_mismatch_cost", 5.0);
    let (first, second) = (walk_with(&patch), walk_with(&patch));
    assert!(first.state.playing.is_some());
    assert!(first.state.jump_count >= 2);
    assert!(first.foot_skate_mps < 0.5, "{}", first.foot_skate_mps);
    assert_eq!(first.last_pose, second.last_pose);
}

#[test]
fn an_upper_body_that_turns_ahead_leaves_the_legs_their_steps() {
    let plain = walk_with(&root_follow());
    let mut patch = root_follow();
    patch.set("torso_lead_ratio", 1.0);
    patch.set("max_torso_lead_deg", 30.0);
    let leading = walk_with(&patch);
    let more_rad = leading.largest_torso_twist_rad - plain.largest_torso_twist_rad;
    let allowed_rad = 2.0_f32.to_radians()..30.0_f32.to_radians() + 1e-3;
    assert!(allowed_rad.contains(&more_rad), "{more_rad}");
    assert_eq!(leading.state.jump_count, plain.state.jump_count);
    assert_near(leading.foot_skate_mps, plain.foot_skate_mps, 1e-5);
}

#[test]
fn in_a_hybrid_graph_the_blend_space_plays_only_the_steady_walk() {
    let (first, second) = (walk_as_it_is(HYBRID_GRAPH), walk_as_it_is(HYBRID_GRAPH));
    assert_eq!(first.start_blend_ticks, 0);
    assert!(first.straight_blend_ticks > 30);
    assert!(first.stop_blend_ticks < 20);
    assert!(first.state.source_switch_count >= 2);
    assert!(first.foot_skate_mps < 0.5, "{}", first.foot_skate_mps);
    assert_eq!(first.last_pose, second.last_pose);
}

#[test]
fn the_large_database_walks_turns_and_stops_with_planted_feet() {
    let first = walk_as_it_is(MOTION_MATCHING_GRAPH);
    assert!(first.state.playing.is_some());
    assert!((2..=50).contains(&first.state.jump_count));
    assert!(first.foot_skate_mps < 0.65, "{}", first.foot_skate_mps);
    assert_eq!(
        first.last_pose,
        walk_as_it_is(MOTION_MATCHING_GRAPH).last_pose
    );
}

#[derive(Default)]
struct JumpLanding {
    has_ended: bool,
    landing_sec: f32,
    largest_change_of_the_hips_step_m: f32,
    largest_move_without_time_m: f32,
    hips_sink_again_m: f32,
}

/// The character is asked for another speed as it lands.
fn land_from_jump(run_mps: f32, then_asked_mps: f32) -> JumpLanding {
    const JUMP_SEC: f32 = 1.5;
    const JUMP_UP_MPS: f32 = 4.0;
    const GRAVITY_MPS2: f32 = 9.81;
    const LAND_SEC: f32 = JUMP_SEC + 2.0 * JUMP_UP_MPS / GRAVITY_MPS2;
    let mut mannequin = Mannequin::with_graph(MOTION_MATCHING_GRAPH);
    let mut landing = JumpLanding::default();
    let mut has_played = false;
    let (mut lowest_m, mut highest_since_m) = (f32::INFINITY, 0.0_f32);
    let (mut previous_hips, mut previous_step) = (Vec3::ZERO, Vec3::ZERO);
    for tick in 0..240_u8 {
        let time_sec = f32::from(tick) * TICK_SEC;
        let speed_mps = time_sec.min(1.0) * run_mps;
        let in_air = (JUMP_SEC..LAND_SEC).contains(&time_sec);
        let air_sec = time_sec - JUMP_SEC;
        let height_m = air_sec * (JUMP_UP_MPS - 0.5 * GRAVITY_MPS2 * air_sec);
        mannequin.rise_to(if in_air { height_m.into() } else { 0.0 });
        mannequin.walk_on(speed_mps);
        mannequin.steer(|input| {
            input.asked_speed_mps = if time_sec < LAND_SEC {
                speed_mps
            } else {
                then_asked_mps
            };
            input.local_move_input.y = if input.asked_speed_mps > 0.0 {
                -1.0
            } else {
                0.0
            };
            input.on_ground = !in_air;
            input.vertical_speed_mps = if in_air {
                JUMP_UP_MPS - GRAVITY_MPS2 * air_sec
            } else {
                0.0
            };
            input.posture = if in_air {
                Posture::Jumping
            } else {
                Posture::Grounded
            };
        });
        mannequin.stage.ticks(1);
        let lands = mannequin.run().landing.is_some();
        has_played |= lands;
        if lands {
            landing.landing_sec += TICK_SEC;
        }
        landing.has_ended |= has_played && !lands;

        let entity = mannequin.entity;
        let shown = mannequin.stage.model_matrices(entity).to_vec();
        mannequin.stage.tick(0.0);
        let stage = &mannequin.stage;
        for (again, shown) in stage.model_matrices(entity).iter().zip(&shown) {
            let moved_m = distance(again.w_axis.truncate(), shown.w_axis.truncate());
            landing.largest_move_without_time_m = landing.largest_move_without_time_m.max(moved_m);
        }
        let engine: &AnimationEngine = stage.world.service().unwrap();
        let inspected = engine.inspect_entity(&stage.world, entity);
        assert_eq!(inspected["landing_clip"].as_str() != Some(""), lands);

        let hips = mannequin.bone_in_world(BoneId::Hips);
        let step = hips - previous_hips;
        if time_sec > LAND_SEC {
            let change_m = distance(step, previous_step);
            landing.largest_change_of_the_hips_step_m =
                landing.largest_change_of_the_hips_step_m.max(change_m);
            if hips.y < lowest_m {
                lowest_m = hips.y;
                highest_since_m = hips.y;
                landing.hips_sink_again_m = 0.0;
            }
            highest_since_m = highest_since_m.max(hips.y);
            let sinks_m = highest_since_m - hips.y;
            landing.hips_sink_again_m = landing.hips_sink_again_m.max(sinks_m);
        }
        (previous_hips, previous_step) = (hips, step);
    }
    landing
}

#[test]
fn a_run_lands_from_a_jump_through_the_landing_clip_without_a_pop() {
    let landing = land_from_jump(4.0, 4.0);
    assert!(landing.has_ended);
    let moved_m = landing.largest_move_without_time_m;
    assert!(moved_m < 1e-4, "{moved_m}");
    let change_m = landing.largest_change_of_the_hips_step_m;
    assert!(change_m < 0.05, "{change_m}");
}

#[test]
fn a_character_asked_to_stop_or_to_walk_leaves_the_landing_of_a_run_early() {
    let running_on_sec = land_from_jump(4.0, 4.0).landing_sec;
    for asked_mps in [0.0, 1.4] {
        let landing = land_from_jump(4.0, asked_mps);
        assert!(landing.has_ended);
        assert!(landing.landing_sec < 0.4, "{}", landing.landing_sec);
        assert!(landing.landing_sec < running_on_sec - 0.1);
        let change_m = landing.largest_change_of_the_hips_step_m;
        assert!(change_m < 0.05, "{change_m}");
    }
}

#[test]
fn the_knees_bend_only_once_after_a_jump_on_the_spot() {
    let landing = land_from_jump(0.0, 0.0);
    assert!(landing.has_ended);
    assert!(
        landing.hips_sink_again_m < 0.02,
        "{}",
        landing.hips_sink_again_m
    );
}

#[test]
fn turning_right_round_takes_the_same_clip_whichever_side_the_stick_leans_to() {
    let turn_back = |stick_x: f32| {
        const WALK_MPS: f32 = 1.25;
        const TURN_TICK: u8 = 150;
        let mut mannequin = Mannequin::with_graph(MOTION_MATCHING_GRAPH);
        mannequin.steer(|input| {
            input.asked_speed_mps = WALK_MPS;
            input.local_move_limits = GroundMoveLimits {
                acceleration_mps2: 3.5,
                deceleration_mps2: 2.0,
                turn_rate_rad_per_sec: PI,
                turn_friction_per_sec: 3.0,
                face_before_accelerating: true,
                ..GroundMoveLimits::default()
            };
        });
        for tick in 0..=TURN_TICK + 8 {
            mannequin.walk_on(WALK_MPS * (f32::from(tick) * TICK_SEC).min(1.0));
            mannequin.steer(|input| {
                input.local_move_input = if tick < TURN_TICK {
                    Vec2::new(0.0, -1.0)
                } else {
                    Vec2::new(stick_x, 1.0)
                };
            });
            mannequin.stage.ticks(1);
        }
        let motion = &mannequin.run().motion_matching;
        (motion.jump_count, motion.current_frame)
    };
    assert_eq!(turn_back(-0.01), turn_back(0.01));
}
