//! How the player's character moves its body, with each setup of its animation.

mod body;
mod measure;
mod movies;
mod quality;
mod stick;
mod variants;

use plana_anim::components::AnimationGraphPlayer;
use plana_anim::runtime::AnimatorRuntime;
use plana_asset::humanoid::BoneId;
use plana_core::angle::Radians;
use plana_core::asset_path::AnimationGraphPath;
use plana_core::input::KeyCode;
use plana_core::json_object;
use plana_core::math::{Vec2, Vec3, Vec4, WorldPosition, wrap_signed_rad, yaw_rad_of};
use plana_physics::character::{CharacterMoveInput, CharacterMovement};
use plana_playtest::Held;
use plana_render_extract::{FrameRequest, RenderExtractor};
use plana_world::components::Transform;
use plana_world::debug_draw::DebugDraw;

use crate::session::Session;
use body::shown_animation;
use stick::{BACK, FORWARD, RIGHT};

/// A long way without anything in it.
const LANE_X_M: f64 = 20.0;
const LANE_START_Z_M: f64 = 24.0;

fn motion_matching_session() -> Session {
    let mut session = Session::new();
    let player = session.player;
    let world = session.world_and_edits().0;
    let graph = world.get_mut::<AnimationGraphPlayer>(player).unwrap();
    graph.graph = Some(AnimationGraphPath::from_text(
        "engine://animation_graphs/humanoid_motion_matching.animgraph.json",
    ));
    session
}

fn start_at(session: &mut Session, at: [f64; 3], yaw_deg: f32) {
    session.set_camera(yaw_deg, 15.0);
    session.place_player(at[0], at[1], at[2], yaw_deg);
    session.ticks(60);
}

#[test]
fn a_teleported_motion_matching_player_stands_on_its_capsule() {
    let mut session = motion_matching_session();
    start_at(&mut session, [LANE_X_M, 0.05, LANE_START_Z_M], 0.0);
    session.walk_forward(90);
    start_at(&mut session, [LANE_X_M, 0.05, LANE_START_Z_M - 10.0], 0.0);
    let off = session.bone(BoneId::Hips).offset_from(session.at());
    assert!(off.x.hypot(off.z) < 0.15, "{off:?}");
}

#[test]
fn a_clip_that_starts_over_goes_on_with_the_same_part_of_the_step() {
    const STEPS_SEC: f32 = 2.0 / 3.0;
    let mut session = motion_matching_session();
    start_at(&mut session, [LANE_X_M, 0.05, LANE_START_Z_M], 0.0);
    let running = Held {
        keys: &[KeyCode::LeftShift],
        ..Held::FORWARD
    };
    session.hold(150, running);
    let playing = |session: &Session| {
        let run = session.get::<AnimatorRuntime>(session.player);
        run.motion_matching.playing.unwrap()
    };
    let mut before = playing(&session);
    let mut times_started_over = 0;
    for _ in 0..120 {
        session.hold(1, running);
        let now = playing(&session);
        assert_eq!(now.clip, before.clip);
        let back_sec = before.time_sec + 1.0 / 60.0 - now.time_sec;
        if back_sec > 0.1 {
            times_started_over += 1;
            assert!((back_sec - STEPS_SEC).abs() < 0.01, "{back_sec}");
        }
        before = now;
    }
    assert!(times_started_over > 1);
}

#[test]
fn the_hips_rise_with_a_player_that_runs_up_the_stairs() {
    let mut session = Session::new();
    start_at(&mut session, [-7.0, 0.05, 1.5], 0.0);
    let mut heights_m = Vec::new();
    while session.at().y < 1.1 {
        session.hold(
            1,
            Held {
                keys: &[KeyCode::LeftShift],
                ..Held::FORWARD
            },
        );
        let at = session.at();
        if at.y > 0.2 {
            heights_m.push(session.bone(BoneId::Hips).y - at.y);
        }
    }
    let mean_m = heights_m.iter().sum::<f64>() / heights_m.len() as f64;
    assert!(mean_m > 0.72, "{mean_m}");
}

#[test]
fn a_motion_matching_player_of_any_size_moves_as_fast_as_its_game_asks() {
    for (size, walk_mps, sprint_mps) in [(1.0, 2.0, 6.0), (0.6, 1.25, 3.7), (1.5, 1.6, 5.0)] {
        let mut session = motion_matching_session();
        let player = session.player;
        let world = session.world_and_edits().0;
        let character = world.get_mut::<CharacterMovement>(player).unwrap();
        character.walk_speed_mps = walk_mps;
        character.sprint_speed_mps = sprint_mps;
        world.get_mut::<Transform>(player).unwrap().edit(|place| {
            place.scale = Vec3::splat(size);
        });
        for (keys, asked_mps) in [(&[][..], walk_mps), (&[KeyCode::LeftShift][..], sprint_mps)] {
            start_at(&mut session, [LANE_X_M, 0.05, LANE_START_Z_M], 0.0);
            let held = Held {
                keys,
                ..Held::FORWARD
            };
            session.hold(120, held);
            let before = session.at();
            session.hold(60, held);
            let went = session.at().offset_from(before);
            let speed_mps = went.x.hypot(went.z) as f32;
            assert!(
                (speed_mps / asked_mps - 1.0).abs() < 0.05,
                "size {size}: {speed_mps} of {asked_mps} m/s"
            );
        }
    }
}

#[test]
fn an_aiming_motion_matching_player_runs_any_way_with_its_aim_clips_and_faces_the_aim() {
    let mut session = motion_matching_session();
    start_at(&mut session, [LANE_X_M, 0.05, LANE_START_Z_M - 12.0], 0.0);
    let aim_at = |session: &mut Session, yaw| {
        let player = session.player;
        let world = session.world_and_edits().0;
        let input = world.get_mut::<CharacterMoveInput>(player).unwrap();
        input.facing_yaw_rad = yaw;
    };
    let run = |session: &mut Session, stick, ticks| {
        let keys = &[KeyCode::LeftShift];
        session.hold(
            ticks,
            Held {
                stick,
                keys,
                ..Held::default()
            },
        );
    };
    aim_at(&mut session, Some(Radians(0.0)));
    for stick in [RIGHT, -RIGHT, BACK, FORWARD] {
        run(&mut session, stick, 60);
        let from = session.at();
        run(&mut session, stick, 30);
        let way = session.at().offset_from(from).as_vec3();
        let way = Vec2::new(way.x, -way.z);
        assert!(way.dot(stick) / 0.5 > 2.0, "{stick:?}: {way:?}");
        assert!(way.dot(stick) > 0.95 * way.length(), "{stick:?}: {way:?}");
        let yaw_deg = yaw_rad_of(session.place().forward()).to_degrees();
        assert!(yaw_deg.abs() < 15.0, "{stick:?}: {yaw_deg} degrees");
        let animation = shown_animation(&session);
        assert!(
            stick == FORWARD || animation.contains("_Aim"),
            "{stick:?}: {animation}"
        );
    }
    aim_at(&mut session, None);
    run(&mut session, RIGHT, 120);
    let animation = shown_animation(&session);
    assert!(!animation.contains("_Aim"), "{animation}");
}

#[test]
fn a_player_that_circles_its_target_keeps_its_face_on_it() {
    const NEAR_M: f32 = 3.0;
    let mut session = Session::new();
    start_at(&mut session, [LANE_X_M, 0.05, LANE_START_Z_M - 12.0], 0.0);
    let target = session.at().translated(Vec3::NEG_Z * NEAR_M);
    for (keys, most_deg) in [(&[][..], 15.0), (&[KeyCode::LeftShift][..], 30.0)] {
        for tick in 0..150 {
            let yaw_rad = yaw_rad_of(target.offset_from(session.at()).as_vec3());
            session.set_camera(yaw_rad.to_degrees(), 15.0);
            let player = session.player;
            let world = session.world_and_edits().0;
            let input = world.get_mut::<CharacterMoveInput>(player).unwrap();
            input.facing_yaw_rad = Some(Radians(yaw_rad));
            let held = Held {
                stick: RIGHT,
                keys,
                ..Held::default()
            };
            session.hold(1, held);
            let faces_rad = yaw_rad_of(session.place().forward());
            let off_deg = wrap_signed_rad(yaw_rad - faces_rad).to_degrees().abs();
            assert!(
                tick < 60 || off_deg < most_deg,
                "{keys:?} {tick}: {off_deg}"
            );
        }
    }
}

/// The debug lines stay after the tick for which a picture that keeps them is asked.
fn draw_a_tick(session: &mut Session, stick: Vec2) {
    let world = session.world_and_edits().0;
    let extractor = world.service_mut::<RenderExtractor>().unwrap();
    extractor.request(FrameRequest::default());
    let held = Held {
        stick,
        ..Held::default()
    };
    session.hold(1, held);
}

/// The lines in this color, seen from above.
fn flat_lines(session: &Session, color: Vec4) -> Vec<[Vec2; 2]> {
    let flat = |at: WorldPosition| Vec2::new(at.x as f32, at.z as f32);
    let lines = session.world.service::<DebugDraw>().unwrap().lines();
    let drawn = lines
        .iter()
        .filter(|line| (line.style.color - color).length() < 1e-4);
    drawn
        .map(|line| [flat(line.start), flat(line.end)])
        .collect()
}

#[test]
fn locomotion_lines_show_the_move_input_and_both_motion_matching_paths_ahead() {
    const INPUT: Vec4 = Vec4::new(0.25, 0.55, 1.0, 1.0);
    const PREDICTED: Vec4 = Vec4::new(0.25, 0.95, 0.35, 1.0);
    const PLAYING: Vec4 = Vec4::new(1.0, 0.6, 0.15, 1.0);
    let mut session = motion_matching_session();
    session
        .patch_tuning("debug_draw", &json_object! {"locomotion": true})
        .unwrap();
    session.ticks(30);
    draw_a_tick(&mut session, Vec2::ZERO);
    assert_eq!(flat_lines(&session, INPUT).len(), 0);
    assert_ne!(
        session.world.service::<DebugDraw>().unwrap().lines().len(),
        0
    );

    session.walk_forward(60);
    draw_a_tick(&mut session, FORWARD);
    let input = flat_lines(&session, INPUT);
    assert_eq!(input.len(), 3);
    let pushed = input[0][1] - input[0][0];
    assert!(pushed.length() > 0.9);
    for color in [PREDICTED, PLAYING] {
        let path = flat_lines(&session, color);
        assert_eq!(path.len(), 3);
        let travel = path[2][1] - path[0][0];
        assert!(travel.length() > 0.5, "{travel:?}");
        assert!(travel.normalize().dot(pushed.normalize()) > 0.8);
    }
}
