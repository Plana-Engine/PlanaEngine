use first_person_sample::FirstPersonSample;
use plana_anim::runtime::{AnimationCacheRuntime, AnimatorRuntime};
use plana_core::angle::Degrees;
use plana_core::input::KeyCode;
use plana_core::math::{Vec2, yaw_forward};
use plana_gameplay::camera_rig::{
    CameraAimRequest, FirstPersonCameraRuntime, ThirdPersonCamera, wants_mouse_lock,
};
use plana_gameplay::player::Player;
use plana_physics::character::CharacterMoveInput;
use plana_playtest::{Held, Playtest};
use plana_world::components::{Camera, Transform};

fn start() -> Playtest {
    Playtest::new(Box::new(FirstPersonSample))
}
fn walking_yaw_rad(play: &Playtest) -> f32 {
    let character = play.named("FirstPersonCharacter");
    play.get::<CharacterMoveInput>(character)
        .reference_yaw_rad
        .0
}

#[test]
fn the_first_person_body_blends_back_to_idle_after_a_standing_jump() {
    let mut play = start();
    let player = play.named("FirstPersonCharacter");
    play.ticks(60);
    let cache = play.get::<AnimationCacheRuntime>(player);
    let graph = &cache.graph_use.as_ref().unwrap().graph;
    assert!(!graph.motion_matching.is_enabled());
    assert!(graph.locomotion_samples.len() > 1);
    let ground = play.position(player).y;
    play.hold(
        1,
        Held {
            keys: &[KeyCode::Space],
            ..Held::NOTHING
        },
    );
    play.ticks(20);
    assert!(play.position(player).y > ground + 0.3);
    assert!((0..90).any(|_| {
        play.ticks(1);
        play.get::<AnimationCacheRuntime>(player)
            .last_landing_clip_path
            .contains("JumpStand")
    }));
    play.ticks(90);
    assert!((play.position(player).y - ground).abs() < 0.05);
    assert!(play.get::<AnimatorRuntime>(player).landing.is_none());
}

#[test]
fn looking_turns_the_camera_and_the_walking_direction() {
    let mut play = start();
    let turn = Held {
        look_delta: Vec2::new(100.0, 0.0),
        ..Held::NOTHING
    };
    play.hold(1, turn);
    let camera = play.named("PlayerCamera");
    let yaw_deg = play.get::<FirstPersonCameraRuntime>(camera).yaw_deg.0;
    assert!((yaw_deg + 22.0).abs() < 0.01, "{yaw_deg}");
    assert!(wants_mouse_lock(&play.world));

    let eye = play.get::<Transform>(camera);
    let feet = play.position(play.named("FirstPersonCharacter"));
    assert!((eye.position.y - (feet.y + 1.6)).abs() < 1e-3);
    let forward = eye.forward();
    let expected = yaw_forward(yaw_deg.to_radians());
    assert!((forward - expected).length() < 1e-3, "{forward:?}");

    play.ticks(1);
    assert!((walking_yaw_rad(&play) - yaw_deg.to_radians()).abs() < 1e-5);
}

#[test]
fn with_two_rigs_the_character_walks_relative_to_the_active_one() {
    let mut play = start();
    let first_person = play.named("PlayerCamera");
    let order = play.get::<Camera>(first_person).order + 1;
    let world = play.world_and_edits().0;
    let third_person = world.spawn("ThirdPersonView");
    world.insert(third_person, Transform::default());
    world.insert(
        third_person,
        Camera {
            order,
            blend_in_sec: 0.3,
            ..Camera::default()
        },
    );
    world.insert(third_person, ThirdPersonCamera::default());
    let camera = world.entities().make_ref(third_person);
    world.send_request(CameraAimRequest {
        camera,
        yaw_deg: Degrees(90.0),
        pitch_deg: Degrees(-10.0),
    });
    play.ticks(2);
    assert!((walking_yaw_rad(&play) - 90.0_f32.to_radians()).abs() < 1e-4);

    let world = play.world_and_edits().0;
    world.get_mut::<Camera>(third_person).unwrap().is_active = false;
    play.ticks(2);
    let look = play.get::<FirstPersonCameraRuntime>(first_person);
    assert!((walking_yaw_rad(&play) - look.yaw_deg.0.to_radians()).abs() < 1e-5);
}

#[test]
fn in_a_scene_without_a_player_start_the_player_controls_nothing() {
    let mut play = Playtest::before_first_tick(Box::new(FirstPersonSample), |config| {
        config.scene = Some("engine://scenes/default_sandbox.scene.json".to_owned());
    });
    for ticks in [1, 3] {
        play.ticks(ticks);
        let controlled = play.get::<Player>(play.named("PlayerSlot0")).controlled;
        assert_eq!(play.world.entities().resolve(&controlled), None);
    }
}
