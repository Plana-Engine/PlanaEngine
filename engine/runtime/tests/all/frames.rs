use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::math::{Vec3, WorldPosition};
use plana_core::string_id::StringId;
use plana_gameplay::game_state::GameQuitRequest;
use plana_gameplay::player::PlayerInputs;
use plana_physics::components::{BodyMotionKind, Collider, RigidBody};
use plana_physics::requests::{SetBodyVelocityRequest, TeleportRequest};
use plana_runtime::config::{GameQuit, HeadlessClock, RuntimeConfig};
use plana_runtime::runtime::{FrameEnd, Runtime};
use plana_world::components::Transform;
use plana_world::system::SystemStage::Physics;
use plana_world::time::{FixedTime, FrameTime};
use plana_world::world::World;

use crate::arena::{ARENA, ArenaGame, Disk, Play, TICK_SEC};

fn start(disk: &Disk, change: impl FnOnce(&mut RuntimeConfig)) -> Result<Runtime> {
    let mut config = disk.config();
    change(&mut config);
    Runtime::new(config, Some(Box::new(ArenaGame)))
}

#[test]
fn steps_are_only_queued_while_paused_and_run_one_a_frame() {
    let mut play = Play::new();
    play.frames(4);
    play.step_while_paused(1);
    play.frames(1);
    assert_eq!(play.tick(), 5);

    let moved_ticks = |play: &Play| play.recorded_play().length_sec / TICK_SEC;
    play.set_paused(true);
    play.step_while_paused(2);
    play.step_while_paused(1);
    let before = moved_ticks(&play);
    play.frames(1);
    assert!((moved_ticks(&play) - before - 1.0).abs() < 1.0e-6);
    play.frames(5);
    assert!((moved_ticks(&play) - before - 3.0).abs() < 1.0e-6);
}

#[test]
fn single_steps_play_the_same_as_running() {
    let mut running = Play::new();
    running.walk(0, 64);

    for paused_frames in [0, 2] {
        let mut stepped = Play::new();
        stepped.walk(0, 4);
        stepped.set_paused(true);
        for frame in 4..64 {
            stepped.step_while_paused(1);
            stepped.walk(frame, 1);
            stepped.frames(paused_frames);
        }
        let place = |play: &Play| {
            let heroes = play
                .world
                .query::<(&crate::arena::Hero, &plana_world::components::Transform)>();
            let (hero, place) = heroes.first().unwrap();
            (hero.steps, place.position.x, place.position.z)
        };
        assert_eq!(place(&stepped).0, 64);
        // Chance depends on the number of the tick, and the ticks of a pause count too.
        if paused_frames == 0 {
            assert_eq!(place(&stepped), place(&running));
            assert_eq!(
                stepped.simulation_state_hash(),
                running.simulation_state_hash()
            );
        }
    }
}

#[test]
fn an_input_frame_reaches_one_tick_at_any_frame_rate() {
    for frame_hz in [30.0, 60.0, 120.0, 144.0] {
        let mut play = Play::with(|config| {
            config.headless_clock = HeadlessClock::FrameSec(1.0 / frame_hz);
        });
        play.set_paused(true);
        play.frames(5);
        let mut walked = String::new();
        for frame in 0..12 {
            play.step_while_paused(1);
            play.input(0.0, if (5..10).contains(&frame) { 1.0 } else { 0.0 });
            play.frames(1);
            let inputs = play.world.resource::<PlayerInputs>().unwrap();
            let walks = inputs.slots[0].axis_2d(StringId::new("move")).y > 0.5;
            walked.push(if walks { 'w' } else { '.' });
        }
        assert_eq!(walked, ".....wwwww..", "{frame_hz} frames a second");
    }
}

#[test]
fn a_game_second_is_the_same_at_every_tick_rate() {
    for tick_hz in [30, 60, 120] {
        let mut play = Play::with(|config| config.tick_hz = tick_hz);
        play.frames(2 * u64::from(tick_hz));
        assert_eq!(play.tick(), 2 * u64::from(tick_hz));
        let time = play.world.resource::<FixedTime>().unwrap();
        assert_eq!(
            time.step_sec.to_bits(),
            (1.0 / f64::from(tick_hz)).to_bits()
        );
    }
}

#[test]
fn a_tick_rate_out_of_range_does_not_start() {
    let disk = Disk::new();
    for tick_hz in [5, 500] {
        let refused = start(&disk, |config| config.tick_hz = tick_hz);
        let error = refused.err().expect("must be refused");
        assert!(error.message.contains("10..240 Hz"), "{error}");
    }
}

#[test]
fn a_frame_that_owes_too_many_ticks_drops_the_rest_and_counts_it() {
    let mut keeps_up = Play::new();
    keeps_up.frames(5);
    assert_eq!(keeps_up.stats().last_frame_ticks, 1);
    assert_eq!(keeps_up.stats().frames_with_dropped_time, 0);

    let mut play = Play::with(|config| {
        config.headless_clock = HeadlessClock::FrameSec(0.5);
        config.max_ticks_per_frame = 3;
    });
    play.frames(2);
    assert_eq!(play.tick(), 6);
    let stats = play.stats();
    assert_eq!(play.stats().last_frame_ticks, 3);
    assert_eq!(stats.frames_with_dropped_time, 2);
    assert!((stats.dropped_sec - 2.0 * (0.5 - 3.0 * TICK_SEC)).abs() < 1.0e-9);

    // No time of the game passes in a pause.
    play.set_paused(true);
    play.frames(2);
    assert_eq!(play.stats().frames_with_dropped_time, 2);
}

#[test]
fn the_play_speed_changes_how_long_a_tick_is() {
    let mut play = Play::new();
    play.set_play_speed(0.5);
    play.frames(1);
    let delta_sec = |play: &Play| play.world.resource::<FixedTime>().unwrap().delta_sec;
    assert!((f64::from(delta_sec(&play)) - TICK_SEC / 2.0).abs() < 1.0e-6);
    let frame = play.world.resource::<FrameTime>().unwrap();
    assert!((frame.game_delta_sec - TICK_SEC / 2.0).abs() < 1.0e-9);
}

fn quit(play: &mut Play) -> FrameEnd {
    play.send_recorded_request("GameQuitRequest", &Json::object())
        .unwrap();
    play.step_frame().unwrap()
}

#[test]
fn a_game_that_quits_ends_the_program_after_the_frame() {
    let mut play = Play::new();
    play.frames(3);
    play.world.send_request(GameQuitRequest {});
    assert_eq!(play.step_frame().unwrap(), FrameEnd::Quit);
    assert!(play.platform().should_quit());
}

#[test]
fn in_the_editor_a_game_that_quits_only_stops_the_play() {
    let mut play = Play::with(|config| config.game_quit = GameQuit::Play);
    play.walk(0, 3);
    assert_eq!(quit(&mut play), FrameEnd::Continue);
    assert!(play.is_paused());
    assert_eq!(play.tick(), 0);
    assert_eq!(play.count_named("Hero"), 0);
    assert!(!play.platform().should_quit());
}

#[test]
fn a_replay_goes_past_the_point_where_the_game_quit() {
    let mut play = Play::new();
    play.walk(0, 5);
    assert_eq!(quit(&mut play), FrameEnd::Quit);
    let recording = play.build_replay().unwrap();

    let mut watcher = Play::new();
    watcher.start_replay(&recording, None).unwrap();
    watcher.watch();
    assert_eq!(watcher.phase(), "finished");
    assert!(!watcher.platform().should_quit());
}

#[test]
fn two_engines_run_side_by_side() {
    let (mut first, mut second) = (Play::new(), Play::new());
    for frame in 0..40 {
        first.walk(frame, 1);
        second.walk(frame, 1);
    }
    assert_eq!(
        first.simulation_state_hash(),
        second.simulation_state_hash()
    );
    first.load_scene(crate::arena::CAVE).unwrap();
    assert_eq!(second.scene_path(), Some(ARENA));
}

#[test]
fn a_tick_and_a_frame_know_their_time() {
    fn fixed(play: &Play) -> &FixedTime {
        play.world.resource().unwrap()
    }
    let game_sec = |play: &Play| play.world.resource::<FrameTime>().unwrap().game_delta_sec;
    let mut play = Play::new();
    play.frames(2);
    assert_eq!((fixed(&play).tick, fixed(&play).step_sec), (1, TICK_SEC));
    assert!(fixed(&play).deterministic && fixed(&play).real_time);
    assert_eq!(fixed(&play).delta_sec, TICK_SEC as f32);
    assert_eq!(game_sec(&play), TICK_SEC);

    play.set_play_speed(0.5);
    play.frames(1);
    assert_eq!(fixed(&play).speed, 0.5);
    assert_eq!(fixed(&play).delta_sec, (TICK_SEC * 0.5) as f32);
    assert!(!fixed(&play).real_time);
    assert_eq!(game_sec(&play), TICK_SEC * 0.5);

    play.set_play_speed(1.0);
    play.set_paused(true);
    play.frames(1);
    assert!(fixed(&play).is_paused() && !fixed(&play).real_time);
    assert_eq!((fixed(&play).speed, game_sec(&play)), (0.0, 0.0));
    play.step_while_paused(1);
    play.frames(1);
    assert_eq!(fixed(&play).delta_sec, TICK_SEC as f32);
    assert_eq!(game_sec(&play), TICK_SEC);
}

#[test]
fn a_frame_whose_systems_cannot_be_ordered_says_why() {
    let mut play = Play::new();
    let itself = "test.after_itself";
    play.systems()
        .add(Physics, |_: &mut World| {})
        .named(itself)
        .after(itself);
    let error = play.run().expect_err("must fail");
    assert!(error.message.contains(itself), "{error}");
}

#[test]
fn in_a_pause_a_teleport_places_a_body_and_a_velocity_waits() {
    let mut play = Play::new();
    let ball = play.world.spawn("Ball");
    play.world.insert(ball, Transform::at(0.0, 100.0, 0.0));
    play.world.insert(ball, Collider::default());
    let body = RigidBody {
        motion_kind: BodyMotionKind::Dynamic,
        ..RigidBody::default()
    };
    play.world.insert(ball, body);
    play.set_paused(true);
    play.frames(1);
    let target = play.world.entities().make_ref(ball);
    play.world.send_request(TeleportRequest {
        target,
        position: WorldPosition::new(5.0, 100.0, 0.0),
        ..TeleportRequest::default()
    });
    play.world.send_request(SetBodyVelocityRequest {
        target,
        linear_velocity_mps: Some(Vec3::new(6.0, 0.0, 0.0)),
        ..SetBodyVelocityRequest::default()
    });
    let x = |play: &Play| play.world.expect::<Transform>(ball).position.x;
    play.frames(4);
    assert_eq!(x(&play), 5.0);
    play.set_paused(false);
    play.frames(10);
    assert!((5.5..6.1).contains(&x(&play)), "{}", x(&play));
}
