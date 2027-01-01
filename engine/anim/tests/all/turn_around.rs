use std::f32::consts::TAU;

use plana_anim::components::{AnimationGraphPlayer, Posture};
use plana_anim::runtime::AnimatorRuntime;
use plana_anim::turn_around::{FootPoseFeature, continuous_turn_rad};
use plana_asset::humanoid::BoneId;
use plana_core::asset_path::AnimationGraphPath;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{Vec2, Vec3};
use plana_core::string_id::StringId;
use plana_world::components::ANIMATION_WRITE;

use crate::mannequin::Mannequin;
use crate::stage::{BLEND_SPACE_GRAPH, MOTION_MATCHING_GRAPH};
use crate::walking::walk_facing_ahead;
use crate::{TICK_SEC, assert_near, distance};

const WALK_MPS: f32 = 1.6;
const RUN_MPS: f32 = 4.0;

#[test]
fn a_turn_keeps_its_side_past_half_a_turn() {
    let turned_rad = 200.0_f32.to_radians();
    assert_near(
        continuous_turn_rad(turned_rad - TAU, 0.0, 1.0),
        turned_rad,
        1e-5,
    );
    assert_near(
        continuous_turn_rad(TAU - turned_rad, 0.0, -1.0),
        -turned_rad,
        1e-5,
    );
}

#[test]
fn feet_are_apart_by_their_places_and_their_speeds() {
    let still = FootPoseFeature::default();
    assert_eq!(still.distance_m(&still), 0.0);
    let mut moving = still;
    moving.positions_m[0] = Vec3::new(0.3, 0.0, 0.0);
    moving.velocities_mps[1] = Vec3::new(0.0, 0.0, 4.0);
    assert_near(still.distance_m(&moving), 0.5, 1e-6);
}

#[test]
fn reversing_plays_a_turn_and_ends_facing_the_new_way() {
    for speed_mps in [WALK_MPS, RUN_MPS] {
        let mut mannequin = Mannequin::new();
        for _ in 0..60 {
            let starts_from_rest = mannequin.step(speed_mps);
            assert!(!starts_from_rest.turn_around.is_turning());
        }
        let graph = mannequin.stage.graph(BLEND_SPACE_GRAPH);
        assert!(mannequin.step(-speed_mps).turn_around.is_turning());
        mannequin.steps(10, -speed_mps);
        assert!(mannequin.pelvis_yaw_rad().abs() < mannequin.yaw_rad);
        let mut active_sec = 11.0 * TICK_SEC;
        while active_sec < 2.0 && mannequin.step(-speed_mps).turn_around.is_turning() {
            active_sec += TICK_SEC;
        }
        assert_near(active_sec, graph.turn_around.duration_sec, 0.04);
        for _ in 0..40 {
            assert!(!mannequin.step(-speed_mps).turn_around.is_turning());
        }
        assert!(mannequin.pelvis_yaw_rad().cos() < -0.85);
    }
}

#[test]
fn a_character_without_its_graph_can_turn_back() {
    let mut mannequin = Mannequin::new();
    let player = AnimationGraphPlayer {
        graph: Some(AnimationGraphPath::from_text(
            "engine://animation_graphs/missing.animgraph.json",
        )),
        ..AnimationGraphPlayer::default()
    };
    mannequin.stage.world.insert(mannequin.entity, player);
    mannequin.steps(60, RUN_MPS);
    assert!(!mannequin.step(-RUN_MPS).turn_around.is_turning());
}

#[test]
fn a_turn_ends_when_its_player_lets_go_or_its_clips_go_away() {
    let mut mannequin = Mannequin::new();
    let start_turn = |mannequin: &mut Mannequin| {
        mannequin.steps(60, WALK_MPS);
        assert!(mannequin.step(-WALK_MPS).turn_around.is_turning());
    };
    start_turn(&mut mannequin);
    assert!(!mannequin.step(0.0).turn_around.is_turning());

    start_turn(&mut mannequin);
    let without_clips = json_object! {"turn_around": json_object! {
        "clips": Json::array(), "run_clips": Json::array(),
    }};
    mannequin
        .stage
        .patch_graph(BLEND_SPACE_GRAPH, &without_clips);
    assert!(!mannequin.step(-WALK_MPS).turn_around.is_turning());
}

#[test]
fn a_crouching_character_plays_no_turn() {
    let mut mannequin = Mannequin::new();
    mannequin.steer(|input| input.crouching = true);
    mannequin.steps(60, WALK_MPS);
    for _ in 0..30 {
        assert!(!mannequin.step(-WALK_MPS).turn_around.is_turning());
    }
}

#[test]
fn a_change_of_state_does_not_lean_the_body_twice() {
    let mut mannequin = Mannequin::new();
    mannequin.steps(18, RUN_MPS);
    assert!(mannequin.run().locomotion.lean_rad.y.abs() > 0.05);
    let before = mannequin.bone(BoneId::Head);
    mannequin.take_posture(Posture::Jumping);
    mannequin.step(RUN_MPS);
    assert!(distance(mannequin.bone(BoneId::Head), before) < 0.02);
}

#[test]
fn a_jump_starts_as_long_before_the_flight_as_the_body_leaves_the_ground() {
    let start_sec_of = |falling, takeoff_sec| {
        let mut mannequin = Mannequin::with_graph(MOTION_MATCHING_GRAPH);
        mannequin.step(WALK_MPS);
        mannequin.steer(|input| {
            input.posture = Posture::Jumping;
            input.falling = falling;
            input.takeoff_sec = takeoff_sec;
        });
        mannequin.step(WALK_MPS).state_local_time_sec
    };
    let flight_sec = start_sec_of(false, 0.0);
    assert_near(start_sec_of(false, 0.05), flight_sec - 0.05, 1e-5);
    assert_eq!(start_sec_of(false, 1.0), 0.0);
    assert!(start_sec_of(true, 0.0) >= flight_sec);
}

#[test]
fn only_a_fall_steps_off_a_ledge() {
    let mut falls_with_step = 0;
    for more_ticks in [0, 7, 14, 21, 28, 35] {
        for falling in [false, true] {
            let mut mannequin = Mannequin::with_graph(MOTION_MATCHING_GRAPH);
            mannequin.steps(60 + more_ticks, WALK_MPS);
            mannequin.steer(|input| {
                input.posture = Posture::Jumping;
                input.falling = falling;
            });
            let chosen = mannequin.step(WALK_MPS).state_moving_clip.unwrap();
            let graph = mannequin.stage.graph(MOTION_MATCHING_GRAPH);
            let jump = &graph.states[&StringId::new("Jumping")];
            let is_step = jump.moving_clips[chosen].only_falls;
            assert!(falling || !is_step, "{more_ticks}: {chosen}");
            falls_with_step += u32::from(is_step);
        }
    }
    assert!(falls_with_step > 3, "{falls_with_step}");
}

#[test]
fn a_running_jump_leaves_from_the_foot_on_the_ground() {
    let mut chosen = [false; 2];
    for more_ticks in [0, 12, 24, 36] {
        let mut mannequin = Mannequin::new();
        mannequin.steps(60 + more_ticks, RUN_MPS);
        mannequin.take_posture(Posture::Jumping);
        let index = mannequin.step(RUN_MPS).state_moving_clip.unwrap();
        let graph = mannequin.stage.graph(BLEND_SPACE_GRAPH);
        let jump = &graph.states[&StringId::new("Jumping")];
        let takeoff = &jump.moving_clips[index];
        assert!(!takeoff.only_falls);
        chosen[usize::from(takeoff.clip_path.as_str().ends_with("Mirror"))] = true;
    }
    assert_eq!(chosen, [true; 2]);

    let mut standing = Mannequin::new();
    standing.step(0.0);
    standing.take_posture(Posture::Jumping);
    assert_eq!(standing.step(0.0).state_moving_clip, None);
}

#[test]
fn walking_off_starts_with_the_step_that_the_standing_feet_can_take() {
    let first_phase_after = |stale_phase| {
        let mut mannequin = Mannequin::new();
        mannequin.steps(10, 0.0);
        let world = &mut mannequin.stage.world;
        let run = world.get_mut_with::<AnimatorRuntime>(&ANIMATION_WRITE, mannequin.entity);
        run.unwrap().normalized_phase = stale_phase;
        mannequin.step(WALK_MPS).normalized_phase
    };
    let first = first_phase_after(0.0);
    for stale_phase in [0.25, 0.5, 0.75] {
        assert_near(first_phase_after(stale_phase), first, 0.01);
    }
}

#[test]
fn a_character_that_backs_away_from_what_it_faces_does_not_turn_round() {
    const WALK_MPS: f32 = 1.6;
    let mut mannequin = Mannequin::new();
    let entity = mannequin.entity;
    let ahead = Vec2::new(0.0, -1.0);
    for _ in 0..60 {
        mannequin.walk_on(WALK_MPS);
        walk_facing_ahead(&mut mannequin.stage, entity, ahead * WALK_MPS, ahead);
        mannequin.stage.ticks(1);
    }
    assert!(!mannequin.run().turn_around.is_turning(), "setup");
    mannequin.walk_on(WALK_MPS);
    walk_facing_ahead(&mut mannequin.stage, entity, ahead * WALK_MPS, -ahead);
    mannequin.stage.ticks(1);
    assert!(!mannequin.run().turn_around.is_turning());
}
