use plana_core::math::{Vec2, Vec3};
use plana_gameplay::camera_rig::ThirdPersonCameraRuntime;
use plana_gameplay::player::Player;
use plana_physics::character::{CharacterControllerRuntime, CharacterMovementState};
use plana_physics::ragdoll::{Ragdoll, RagdollRuntime, RagdollState};
use plana_physics::requests::RagdollActivateRequest;
use plana_playtest::{Held, Playtest};
use third_person_sample::ThirdPersonSample;

use crate::session::Session;

fn before_first_tick() -> Playtest {
    Playtest::before_first_tick(Box::new(ThirdPersonSample), |_| {})
}
fn camera_yaw_deg(play: &Playtest) -> f32 {
    let look = play.get::<ThirdPersonCameraRuntime>(play.named("PlayerCamera"));
    look.orbit_yaw_deg.0
}
/// How far one tick of walking forward brings the player.
fn step_m(play: &mut Playtest) -> Vec3 {
    let before = play.position(play.named("PlayerMannequin"));
    play.hold(1, Held::FORWARD);
    let after = play.position(play.named("PlayerMannequin"));
    after.offset_from(before).as_vec3()
}

#[test]
fn a_fast_restart_into_a_fresh_runtime_keeps_every_field_and_the_walk_goes_on() {
    let mut original = Session::new();
    original.walk_forward(30);
    original.hold(
        60,
        Held {
            look_delta: Vec2::new(4.0, 0.0),
            ..Held::FORWARD
        },
    );
    let file = original.saves.path().join("fast_restart.json");
    let file = file.to_str().unwrap().to_owned();
    original.write_fast_restart(&file).unwrap();

    let mut restarted = before_first_tick();
    assert_eq!(
        restarted.load_fast_restart(&file).unwrap(),
        Vec::<String>::new()
    );
    assert_eq!(restarted.tick(), original.tick());
    let written = original.fast_restart_to_json().unwrap();
    assert_eq!(restarted.fast_restart_to_json().unwrap(), written);

    let steps = [step_m(&mut original), step_m(&mut restarted)];
    assert_eq!(camera_yaw_deg(&restarted), camera_yaw_deg(&original));
    assert!(camera_yaw_deg(&original).abs() > 5.0);
    assert!(steps[0].length() > 0.01);
    assert!(steps[1].length() > 0.5 * steps[0].length(), "{steps:?}");
    let alike = steps[0].normalize().dot(steps[1].normalize());
    assert!(alike > 0.99, "{steps:?}");
}

#[test]
fn a_swapped_game_keeps_every_field_and_the_walk_goes_on() {
    let mut session = Session::new();
    session.walk_forward(60);
    let written = session.fast_restart_to_json().unwrap();
    let tick = session.tick();
    let dropped = session
        .swap_game(Some(Box::new(ThirdPersonSample)))
        .unwrap();
    assert_eq!(dropped, Vec::<String>::new());
    assert_eq!(session.tick(), tick);
    assert_eq!(session.fast_restart_to_json().unwrap(), written);
    assert!(step_m(&mut session).length() > 0.01);
}

#[test]
fn a_player_who_was_a_ragdoll_at_a_swap_gets_back_on_its_feet() {
    let mut session = Session::new();
    let player = session.player;
    let world = session.world_and_edits().0;
    world.insert(player, Ragdoll::default());
    let target = world.entities().make_ref(player);
    session.ticks(1);
    let fall = RagdollActivateRequest {
        target,
        impulse_ns: Vec3::ZERO,
    };
    session.world_and_edits().0.send_request(fall);
    session.ticks(3);
    assert!(session.get::<RagdollRuntime>(player).is_physics_active());

    session
        .swap_game(Some(Box::new(ThirdPersonSample)))
        .unwrap();
    session.ticks(3);
    let player = session.named("PlayerMannequin");
    let ragdoll = session.get::<RagdollRuntime>(player);
    assert_eq!(ragdoll.state, RagdollState::Inactive);
    let character = session.get::<CharacterControllerRuntime>(player);
    assert_ne!(character.state, CharacterMovementState::Ragdoll);
}

#[test]
fn a_restart_before_the_first_tick_still_gives_the_player_a_character() {
    let has_character = |play: &Playtest| {
        let players = play.world.query::<&Player>();
        let player = players.first().expect("a player");
        play.world.entities().resolve(&player.controlled).is_some()
    };
    let mut swapped = before_first_tick();
    let file = swapped.saves.path().join("fast_restart.json");
    let file = file.to_str().unwrap().to_owned();
    swapped.write_fast_restart(&file).unwrap();
    swapped
        .swap_game(Some(Box::new(ThirdPersonSample)))
        .unwrap();
    assert_eq!(swapped.find("PlayerMannequin"), None);
    swapped.ticks(5);
    assert!(has_character(&swapped));

    let mut restarted = before_first_tick();
    restarted.load_fast_restart(&file).unwrap();
    restarted.ticks(5);
    assert!(has_character(&restarted));
}
