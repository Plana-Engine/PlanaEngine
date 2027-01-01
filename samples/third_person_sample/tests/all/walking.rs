use plana_anim::components::{LocomotionInputRuntime, Posture};
use plana_anim::runtime::{AnimationCacheRuntime, AnimatorRuntime};
use plana_asset::humanoid::BoneId;
use plana_core::asset_path::PrefabPath;
use plana_core::input::KeyCode;
use plana_core::string_id::StringId;
use plana_playtest::{Held, Playtest};
use plana_world::prefab::SpawnOptions;
use third_person_sample::ThirdPersonSample;

use crate::course::build_course;
use crate::session::Session;

fn settle_at(session: &mut Session, x: f64, y: f64, z: f64) {
    session.place_player(x, y, z, 0.0);
    session.ticks(60);
}
fn posture(session: &Session) -> &LocomotionInputRuntime {
    session.get(session.player)
}

#[test]
fn a_running_jump_lands_and_returns_to_the_blend_space() {
    let mut session = Session::new();
    settle_at(&mut session, 20.0, 0.05, 24.0);
    let player = session.player;
    let cache = session.get::<AnimationCacheRuntime>(player);
    let graph = &cache.graph_use.as_ref().unwrap().graph;
    assert!(!graph.motion_matching.is_enabled());
    assert!(graph.locomotion_samples.len() > 1);
    let sprint = Held {
        keys: &[KeyCode::LeftShift],
        ..Held::FORWARD
    };
    session.hold(90, sprint);
    session.hold(
        1,
        Held {
            keys: &[KeyCode::LeftShift, KeyCode::Space],
            ..sprint
        },
    );
    session.hold(15, sprint);
    assert_eq!(posture(&session).posture, Posture::Jumping);
    assert!((0..90).any(|_| {
        session.hold(1, sprint);
        session
            .get::<AnimationCacheRuntime>(player)
            .last_landing_clip_path
            .contains("JumpLeap")
    }));
    session.hold(90, sprint);
    assert!(session.character().is_grounded);
    assert!(session.get::<AnimatorRuntime>(player).landing.is_none());
    assert!(posture(&session).locomotion_speed_mps > 2.5);
}

#[test]
fn a_long_drop_plays_a_heavy_landing_then_releases_the_player() {
    let mut session = Session::new();
    settle_at(&mut session, 20.0, 0.05, 24.0);
    session.place_player(20.0, 6.0, 24.0, 0.0);
    let player = session.player;
    let landing = (0..120).find_map(|_| {
        session.ticks(1);
        session.get::<AnimatorRuntime>(player).full_body_montage
    });
    assert_eq!(landing, Some(StringId::new("LandHeavy")));
    session.ticks(150);
    assert!(session.character().is_grounded);
    assert_eq!(
        session.get::<AnimatorRuntime>(player).full_body_montage,
        None
    );
}

#[test]
fn a_player_hops_onto_the_higher_jump_block() {
    let mut session = Session::new();
    session.ticks(30);
    const MAX_HOP_TICKS: u32 = 900; // 15 s at the 1.6 m/s walk
    let stands_on_block = (0..MAX_HOP_TICKS).any(|tick| {
        let keys: &[KeyCode] = if tick % 2 == 0 {
            &[KeyCode::Space]
        } else {
            &[]
        };
        session.hold(
            1,
            Held {
                keys,
                ..Held::FORWARD
            },
        );
        session.at().y > 1.1 && session.character().is_grounded
    });
    assert!(stands_on_block, "{:?}", session.at());
    assert!(session.at().z < -4.0);
}

#[test]
fn toes_stay_out_of_the_stairs_at_every_gait() {
    let mut session = Session::new();
    build_course(&mut session);
    for keys in [&[][..], &[KeyCode::KeyC], &[KeyCode::LeftShift]] {
        settle_at(&mut session, -7.0, 0.0, -1.5);
        let mut deepest_m: f64 = 0.0;
        for _ in 0..400 {
            if session.at().z <= -6.0 {
                break;
            }
            session.hold(
                1,
                Held {
                    keys,
                    ..Held::FORWARD
                },
            );
            for toes in [BoneId::LeftToes, BoneId::RightToes] {
                let ball = session.bone(toes);
                let step = ((-3.0 - ball.z) / 0.45).floor() + 1.0;
                deepest_m = deepest_m.max(step.clamp(0.0, 6.0) * 0.2 - ball.y);
            }
        }
        assert!(session.at().y > 1.1, "{keys:?}: {:?}", session.at());
        assert!(deepest_m < 0.04, "{keys:?}: {deepest_m} m");
    }
}

#[test]
fn stairs_and_a_ramp_are_walked_down_smoothly() {
    let mut session = Session::new();
    build_course(&mut session);
    settle_at(&mut session, -7.0, 1.2, -8.0);
    assert!(session.at().y > 1.0);
    let back = Held {
        stick: -Held::FORWARD.stick,
        ..Held::default()
    };
    let hips_m: Vec<f64> = (0..330)
        .map(|tick| {
            session.hold(1, back);
            assert_eq!(posture(&session).posture, Posture::Grounded, "tick {tick}");
            session.bone(BoneId::Hips).y
        })
        .collect();
    assert!(session.at().y < 0.05, "{:?}", session.at());
    let largest_mps2 = hips_m
        .windows(3)
        .map(|at| (at[2] - 2.0 * at[1] + at[0]).abs() * 3600.0)
        .fold(0.0, f64::max);
    assert!(largest_mps2 < 100.0, "{largest_mps2} m/s2");

    settle_at(&mut session, -7.0, 0.62, -10.35);
    let standing = session.at();
    session.ticks(120);
    assert!(session.at().y > 0.3);
    assert!((session.at().z - standing.z).abs() < 0.005);
}

#[test]
fn feet_stay_down_in_front_of_a_wall_and_a_ledge_is_a_fall_at_once() {
    let mut session = Session::new();
    build_course(&mut session);
    settle_at(&mut session, 0.0, 0.0, -3.0);
    session.walk_forward(30);
    assert!(posture(&session).locomotion_speed_mps > 1.0);
    for _ in 0..150 {
        session.walk_forward(1);
        let feet = session.feet();
        assert!(
            feet.left_foot_ground_model_m
                .y
                .max(feet.right_foot_ground_model_m.y)
                < 0.1
        );
    }
    assert!(posture(&session).locomotion_speed_mps < 0.05);

    settle_at(&mut session, 0.0, 2.4, -13.0);
    let falls = (0..180).any(|_| {
        session.walk_forward(1);
        posture(&session).posture == Posture::Jumping
    });
    assert!(falls);
    assert!(session.at().y > 2.1);
    session.walk_forward(1);
    // The jump clip starts where its fall begins, not with the takeoff.
    let cache = session.get::<AnimationCacheRuntime>(session.player);
    let graph = &cache.graph_use.as_ref().unwrap().graph;
    let fall_start_sec = graph.states[&StringId::new("Jumping")].fall_start_sec;
    assert!(fall_start_sec > 0.0);
    let animator = session.get::<AnimatorRuntime>(session.player);
    assert!(animator.state_local_time_sec >= fall_start_sec);
}

#[test]
fn a_player_stops_on_its_feet_in_front_of_a_wall() {
    const WALL_Z: f64 = -8.0;
    const FEET: [BoneId; 2] = [BoneId::LeftToes, BoneId::RightToes];
    for (keys, brakes_at_m) in [(&[][..], 0.7), (&[KeyCode::LeftShift][..], 1.2)] {
        let mut session = Session::new();
        build_course(&mut session);
        settle_at(&mut session, -37.0, 0.0, -3.0);
        let ahead = Held {
            keys,
            ..Held::FORWARD
        };
        let mut fastest_mps: f32 = 0.0;
        for _ in 0..360 {
            session.hold(1, ahead);
            let way_m = session.at().z - WALL_Z;
            let speed_mps = session.character().speed_over_ground_mps;
            fastest_mps = fastest_mps.max(speed_mps);
            assert!(
                !(brakes_at_m..brakes_at_m + 0.5).contains(&way_m)
                    || speed_mps > 0.85 * fastest_mps,
                "{speed_mps} m/s {way_m} m before the wall"
            );
            for foot in FEET {
                assert!(session.bone(foot).z > WALL_Z, "{foot:?} in the wall");
            }
        }
        let way_m = session.at().z - WALL_Z;
        assert!((0.35..0.45).contains(&way_m), "stands {way_m} m from it");
        let stood = FEET.map(|foot| session.bone(foot));
        session.hold(60, ahead);
        for (foot, stood) in FEET.into_iter().zip(stood) {
            let moved_m = session.bone(foot).offset_from(stood).as_vec3().length();
            assert!(moved_m < 0.05, "{foot:?} moved {moved_m} m");
        }
    }
}

#[test]
fn a_character_of_a_scene_opened_paused_stands_on_the_ground() {
    let mut play = Playtest::before_first_tick(Box::new(ThirdPersonSample), |_| {});
    let hero = PrefabPath::from_text("game://prefabs/player_mannequin.prefab.json");
    let character = play
        .world
        .commands()
        .spawn_prefab(&hero, SpawnOptions::default());
    play.set_paused(true);
    play.ticks(5);
    let character = play.world.entities().resolve(&character).unwrap();
    let stands: &LocomotionInputRuntime = play.get(character);
    assert_eq!(stands.posture, Posture::Grounded);
    assert!(stands.on_ground);
}
