use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::WorldPosition;
use plana_core::string_id::StringId;
use plana_gameplay::game_state::SceneLoadRequest;
use plana_gameplay::save_game::{LoadGameRequest, SaveGameRequest};
use plana_gameplay::scene_loading::SceneReadyMessage;
use plana_physics::teleports::teleport_to_edited_transform;
use plana_runtime::config::{HeadlessClock, InputRecording};
use plana_world::components::{Name, Transform};
use plana_world::player_settings::SoundSettings;
use plana_world::scene::SCHEMA_VERSION;
use plana_world::weather::Weather;

use crate::arena::{CRATE, Disk, Play, TICK_SEC, at, entity, file, uuid, write};

const BALL_SCENE: &str = "game://scenes/ball.scene.json";
const LAMP: &str = "game://prefabs/lamp.prefab.json";
const LAMP_SCENE: &str = "game://scenes/lamp.scene.json";

fn near(a: f64, b: f64) -> bool {
    (a - b).abs() < 1.0e-9
}

#[test]
fn a_rewound_play_is_in_its_earlier_state_and_goes_on_the_same() {
    let mut play = Play::new();
    play.edit_x(CRATE, 6.0);
    play.walk(0, 60);
    let at_60 = play.simulation_state_hash();
    play.walk(60, 60);
    let at_120 = play.simulation_state_hash();
    assert_ne!(at_60, at_120);
    let played = play.recorded_play();
    assert!(near(played.length_sec, 120.0 * TICK_SEC));
    assert_ne!(played.inputs, []);

    let back = play.rewind(60.0 * TICK_SEC);
    assert!(near(back.time_sec, 60.0 * TICK_SEC));
    assert!(near(back.length_sec, 120.0 * TICK_SEC));
    assert!(play.is_paused());
    assert!(!play.rewind_position().seeking);
    assert_eq!(play.simulation_state_hash(), at_60);
    assert_eq!(play.scene_edits().len(), 1);
    assert!(near(play.x_of(CRATE), 6.0));
    // The timeline still holds the whole play.
    assert_eq!(play.recorded_play(), played);

    // Paused frames do not drop what came later.
    play.frames(3);
    play.rewind(120.0 * TICK_SEC);
    assert_eq!(play.simulation_state_hash(), at_120);

    play.rewind(0.0);
    assert_eq!(play.rewind_position().current_sec, 0.0);
    assert!(near(play.x_of(CRATE), 6.0));

    play.rewind(60.0 * TICK_SEC);
    play.set_paused(false);
    play.walk(60, 60);
    assert_eq!(play.simulation_state_hash(), at_120);

    // Playing on replaces what came after the time rewound to.
    play.rewind(30.0 * TICK_SEC);
    play.set_paused(false);
    play.walk(200, 10);
    assert!(near(play.rewind_position().length_sec, 40.0 * TICK_SEC));
    let branch = play.simulation_state_hash();
    play.rewind(35.0 * TICK_SEC);
    play.rewind(40.0 * TICK_SEC);
    assert_eq!(play.simulation_state_hash(), branch);
}

#[test]
fn nothing_can_be_rewound_before_game_time_passed() {
    let mut play = Play::new();
    play.set_paused(true);
    play.frames(2);
    let error = play.rewind_to(0.0).expect_err("must be refused");
    assert!(error.message.contains("nothing to rewind"), "{error}");
    assert_eq!(play.rewind_position().length_sec, 0.0);
}

#[test]
fn a_rewind_starts_at_the_nearest_keyframe_and_ends_as_from_the_start() {
    let mut play = Play::new();
    play.walk(0, 300);
    let at_300 = play.simulation_state_hash();
    play.walk(300, 150);
    let at_450 = play.simulation_state_hash();
    play.walk(450, 150);
    let at_600 = play.simulation_state_hash();
    let sec = |tick: u32| f64::from(tick) * TICK_SEC;

    let back = play.rewind(sec(450));
    let from = back.from_keyframe_sec.unwrap();
    assert!(from > sec(300) && from <= sec(450), "{from}");
    assert!(back.tick_count < 150);
    assert_eq!(play.simulation_state_hash(), at_450);
    play.rewind(sec(300));
    assert_eq!(play.simulation_state_hash(), at_300);
    play.rewind(sec(600));
    assert_eq!(play.simulation_state_hash(), at_600);

    // Playing on reads only what the keyframe put back.
    play.rewind(sec(300));
    play.set_paused(false);
    play.walk(300, 300);
    assert_eq!(play.simulation_state_hash(), at_600);
    assert!(play.rewind(sec(450)).from_keyframe_sec.unwrap() > sec(300));
    assert_eq!(play.simulation_state_hash(), at_450);

    // A time before the first keyframe loads the scene again; the keyframes still fit after it.
    assert_eq!(play.rewind(sec(2)).from_keyframe_sec, None);
    assert!(play.rewind(sec(450)).from_keyframe_sec.is_some());
    assert_eq!(play.simulation_state_hash(), at_450);
    play.rewind(sec(600));
    assert_eq!(play.simulation_state_hash(), at_600);
}

#[test]
fn without_keyframes_a_rewind_ends_at_the_same_state() {
    let rewound = |recording| {
        let mut play = Play::with(|config| config.input_recording = recording);
        play.walk(0, 240);
        let from = play.rewind(200.0 * TICK_SEC).from_keyframe_sec;
        assert_eq!(
            from.is_some(),
            recording == InputRecording::InputAndKeyframes
        );
        play.simulation_state_hash()
    };
    assert_eq!(
        rewound(InputRecording::Input),
        rewound(InputRecording::InputAndKeyframes)
    );
}

#[test]
fn a_rewind_past_the_recording_names_what_was_recorded() {
    let mut play = Play::with(|config| {
        config.tick_hz = 10;
        config.headless_clock = HeadlessClock::FrameSec(0.5);
    });
    play.frames(7210);
    assert!((play.rewind_position().current_sec - 3605.0).abs() < 1.0e-3);
    assert!(play.rewind_position().past_recording);
    play.set_paused(true);
    let error = play.rewind_to(3604.0).expect_err("must be refused");
    assert!(error.message.contains("only the first 3600"), "{error}");
    assert!((play.rewind_position().current_sec - 3605.0).abs() < 1.0e-3);
    play.rewind_to(1.0).unwrap();
}

#[test]
fn a_rewind_to_the_first_tick_keeps_the_state_the_scene_was_loaded_with() {
    let mut play = Play::new();
    play.frames(5);
    play.world.send_request(SceneLoadRequest {
        next_state: Some(StringId::new("Second")),
        ..SceneLoadRequest::default()
    });
    play.frames(10);
    assert_eq!(play.state(), "Second");
    assert!(play.rewind_position().since_scene_load);
    play.rewind(0.0);
    play.set_paused(false);
    play.frames(5);
    assert_eq!(play.state(), "Second");
}

#[test]
fn a_rewind_runs_with_the_tuning_of_its_time_and_ends_with_the_live_one() {
    for recording in [InputRecording::Input, InputRecording::InputAndKeyframes] {
        let rewinding = || {
            let mut play = Play::with(|config| config.input_recording = recording);
            play.walk(0, 240);
            play.set_speed(33.0);
            play.walk(240, 60);
            play.rewind_to(200.0 * TICK_SEC).unwrap();
            assert_eq!(play.speed(), 3.0);
            play
        };
        let mut play = rewinding();
        play.watch();
        assert_eq!(play.speed(), 33.0);
        let recorded = play.build_replay().unwrap();
        let changes = recorded["replayed_changes"].elements();
        assert_eq!(changes.len(), 1);
        assert_eq!(changes[0]["tick"].as_u64(), Some(200));

        let mut twice = rewinding();
        twice.rewind_to(100.0 * TICK_SEC).unwrap();
        assert_eq!(twice.speed(), 3.0);
        twice.watch();
        assert_eq!(twice.speed(), 33.0);

        let mut stopped = rewinding();
        stopped.stop_replay();
        assert_eq!(stopped.speed(), 33.0);

        let mut changed = rewinding();
        let stagger = json_object! { "stagger_mps": 0.5 };
        changed.patch_tuning("hero", &stagger).unwrap();
        changed.watch();
        assert_eq!(changed.speed(), 33.0);
        let params = changed.world.resource::<crate::arena::HeroParams>();
        assert_eq!(params.unwrap().stagger_mps, 0.5);
    }
}

#[test]
fn an_edit_made_while_playing_is_in_the_rewound_world() {
    let mut play = Play::new();
    play.walk(0, 200);
    play.edit_x(CRATE, 7.0);
    play.walk(200, 10);
    for time in [150.0, 5.0] {
        play.rewind(time * TICK_SEC);
        assert!(near(play.x_of(CRATE), 7.0), "{time}");
        assert_eq!(play.scene_edits().len(), 1);
    }
}

#[test]
fn an_edit_made_right_after_a_save_was_loaded_stays_after_a_rewind() {
    let mut play = Play::new();
    let slot = StringId::new("one");
    play.world.send_request(SaveGameRequest { slot });
    play.frames(1);
    play.world.send_request(LoadGameRequest { slot });
    play.frames(1);
    play.edit_x(CRATE, 7.0);
    play.walk(0, 10);
    play.rewind(5.0 * TICK_SEC);
    assert!(near(play.x_of(CRATE), 7.0), "{}", play.x_of(CRATE));
}

#[test]
fn weather_and_its_lightning_come_back_the_same() {
    let mut play = Play::new();
    let sky = play.world.spawn("Sky");
    let storm = Weather {
        lightnings_per_sec: 1.0,
        ..Weather::default()
    };
    play.world.insert(sky, storm.clone());
    play.frames(1);
    let snow = Weather {
        snow_per_hour_mm: 4.0,
        change_sec: 2.0,
        ..storm
    };
    play.world.insert(sky, snow);
    play.frames(240);
    let seen = play.simulation_state_hash();
    let calm = Weather {
        change_sec: 1.0,
        ..Weather::default()
    };
    play.world.insert(sky, calm);
    play.frames(120);
    assert_ne!(play.simulation_state_hash(), seen);
    play.rewind(241.0 * TICK_SEC);
    assert_eq!(play.simulation_state_hash(), seen);
}

/// A play with a ball that falls from 30 m.
fn drop_ball() -> Play {
    let mut play = Play::with(|config| config.scene = None);
    let ball = json_object! {
        "Transform": at(0.0), "RigidBody": Json::object(), "Collider": Json::object(),
    };
    let scene = file(SCHEMA_VERSION.into(), vec![entity(BALL, "Ball", ball)]);
    write(&play.disk.game(), "scenes/ball.scene.json", &scene);
    play.load_scene("game://scenes/ball.scene.json").unwrap();
    play
}
const BALL: u8 = 7;

/// As the Editor moves it, which gives it the height 0 again.
fn move_ball(play: &mut Play, x: f64) {
    let ball = play.entity(BALL).unwrap();
    let (world, edits) = play.runtime.world_and_edits();
    let mut place = world.get_mut::<Transform>(ball).unwrap();
    place.edit(|place| place.position = WorldPosition::new(x, 0.0, 0.0));
    edits.record_fields(world, ball, "Transform", &["position"]);
    teleport_to_edited_transform(world, ball);
}
fn ball_at(play: &Play) -> WorldPosition {
    let ball = play.entity(BALL).unwrap();
    play.world.expect::<Transform>(ball).position
}

#[test]
fn an_edit_is_not_made_again_over_what_the_game_did_after_it() {
    let mut play = drop_ball();
    play.frames(30);
    move_ball(&mut play, 2.0);
    play.frames(270);
    let (at_300, fallen) = (play.simulation_state_hash(), ball_at(&play));
    assert!(fallen.y < -20.0, "{fallen:?}");
    play.frames(30);
    let back = play.rewind(300.0 * TICK_SEC);
    assert!(back.from_keyframe_sec.is_some());
    assert_eq!(ball_at(&play), fallen);
    assert_eq!(play.simulation_state_hash(), at_300);
}

#[test]
fn a_body_that_was_moved_later_stays_there_in_the_rewound_world() {
    let mut play = drop_ball();
    play.frames(280);
    move_ball(&mut play, 3.0);
    play.frames(20);
    play.rewind(270.0 * TICK_SEC);
    play.set_paused(false);
    play.frames(10);
    assert!(near(ball_at(&play).x, 3.0), "{:?}", ball_at(&play));
}

#[test]
fn a_rewind_to_a_keyframe_keeps_the_settings_of_the_player() {
    let mut play = Play::new();
    play.walk(0, 300);
    let volume = json_object! { "master_volume": 0.25 };
    play.send_recorded_request("SoundSettingsRequest", &volume)
        .unwrap();
    play.walk(300, 10);
    let chosen = play.world.resource::<SoundSettings>().unwrap().clone();
    let keyframe_sec = play.rewind(290.0 * TICK_SEC).from_keyframe_sec.unwrap();
    assert_eq!(play.rewind(keyframe_sec).tick_count, 0);
    assert_eq!(*play.world.resource::<SoundSettings>().unwrap(), chosen);
}

fn sec(ticks: u32) -> f64 {
    f64::from(ticks) * TICK_SEC
}

/// A ball that falls, at this place in the file.
fn write_falling_ball(play: &Play, x: f64) {
    let ball = json_object! {
        "Transform": at(x), "RigidBody": Json::object(), "Collider": Json::object(),
    };
    let scene = file(SCHEMA_VERSION.into(), vec![entity(BALL, "Ball", ball)]);
    write(&play.disk.game(), "scenes/ball.scene.json", &scene);
}

#[test]
fn a_reloaded_scene_file_is_not_applied_again_by_a_rewind() {
    let mut play = Play::with(|config| {
        config.scene = None;
        config.hot_reload = true;
    });
    write_falling_ball(&play, 0.0);
    play.load_scene(BALL_SCENE).unwrap();
    play.frames(150);
    write_falling_ball(&play, 2.0);
    play.frames(1);
    assert!(
        (ball_at(&play).x - 2.0).abs() < 1.0e-3,
        "{:?}",
        ball_at(&play)
    );
    play.frames(149);
    let fallen = ball_at(&play);
    assert!(fallen.y < -5.0, "{fallen:?}");
    play.frames(30);

    let from_sec = play.rewind(sec(300)).from_keyframe_sec.unwrap();
    assert!(from_sec > sec(151), "{from_sec}");
    let rewound = ball_at(&play);
    assert!(
        (rewound.y - fallen.y).abs() < 1.0e-6,
        "{rewound:?} instead of {fallen:?}"
    );
}

fn write_lamp(disk: &Disk, bulb_x: f64) {
    let parent = json_object! { "parent": uuid(20).to_string() };
    let bulb = json_object! { "Transform": at(bulb_x), "ChildOf": parent };
    let root = json_object! { "Transform": Json::object() };
    let parts = vec![entity(20, "Lamp", root), entity(21, "Bulb", bulb)];
    write(&disk.game(), "prefabs/lamp.prefab.json", &file(5, parts));
}
fn bulb_x(play: &Play) -> f64 {
    let parts = play.world.query::<(&Name, &Transform)>();
    let mut bulbs = parts.iter().filter(|(name, _)| name.name == "Bulb");
    bulbs.next().expect("the lamp has a bulb").1.position.x
}

#[test]
fn a_reloaded_prefab_stays_after_a_rewind() {
    let disk = Disk::new();
    write_lamp(&disk, 1.0);
    let placed = json_object! { "Prefab": json_object! { "path": LAMP } };
    let scene = file(
        SCHEMA_VERSION.into(),
        vec![entity(30, "PlacedLamp", placed)],
    );
    write(&disk.game(), "scenes/lamp.scene.json", &scene);
    let mut play = Play::on(disk, |config| {
        config.hot_reload = true;
        config.scene = Some(LAMP_SCENE.to_owned());
    });
    play.frames(180);
    assert_eq!(bulb_x(&play), 1.0);
    write_lamp(&play.disk, 2.0);
    play.frames(10);
    assert_eq!(bulb_x(&play), 2.0);

    assert!(play.rewind(sec(150)).from_keyframe_sec.is_some());
    assert_eq!(bulb_x(&play), 2.0);
}

#[test]
fn a_scene_is_not_ready_again_after_a_rewind_forth() {
    let mut play = Play::new();
    play.walk(0, 300);
    let keyframe_sec = play.rewind(sec(290)).from_keyframe_sec.unwrap();
    play.rewind(0.0);
    let forth = play.rewind(keyframe_sec);
    assert_eq!(forth.from_keyframe_sec, Some(keyframe_sec));
    assert_eq!(forth.tick_count, 0);

    play.set_paused(false);
    for tick in 0..4 {
        play.frames(1);
        let ready = play.world.messages::<SceneReadyMessage>().len();
        assert_eq!(ready, 0, "tick {tick} after the keyframe");
    }
}
