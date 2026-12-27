use horror_sample::HorrorSample;
use horror_sample::chaser::Chaser;
use horror_sample::checkpoints::checkpoint_slot;
use horror_sample::flow::HorrorState;
use plana_anim::runtime::AnimatorRuntime;
use plana_core::string_id::StringId;
use plana_gameplay::save_game::LoadGameRequest;
use plana_world::components::{Camera, SequencePlayer, SequencePlayerRuntime, Transform};

use crate::hotel::{AT_KEY, Hotel};

#[test]
fn the_first_key_plays_the_reveal_once_while_player_and_chaser_wait() {
    let mut hotel = Hotel::in_round();
    let start = hotel.named("ChaserStart");
    let reveal_camera = hotel.named("ChaserRevealCamera");
    let is_running = |hotel: &Hotel| hotel.get::<SequencePlayerRuntime>(start).is_running();
    let shows_reveal = |hotel: &Hotel| hotel.get::<Camera>(reveal_camera).is_active;
    hotel.stand_and_aim_at(AT_KEY, "OfficeKeyItem");
    hotel.tap_interact();
    hotel.ticks(30);
    assert!(is_running(&hotel) && shows_reveal(&hotel));
    // The marker stands at (13, 0, 0), turned around: the first shot looks down the corridor at it.
    let shot = hotel.get::<Transform>(reveal_camera);
    assert!((shot.position.x - 13.0).abs() < 1e-4);
    assert!((3.9..4.8).contains(&shot.position.z), "{shot:?}");
    assert!(shot.forward().z < -0.9);

    let chaser = hotel.named("Chaser");
    let bound = hotel.get::<SequencePlayer>(start).bindings[&StringId::new("Chaser")];
    assert_eq!(hotel.world.entities().resolve(&bound), Some(chaser));
    let is_driven = |hotel: &Hotel| hotel.get::<AnimatorRuntime>(chaser).external_drive_applied;
    let chaser_before = hotel.chaser_place();
    let player_before = hotel.position(hotel.character());
    let player_moved_m =
        |hotel: &Hotel| hotel.position(hotel.character()).distance_to(player_before);
    hotel.run(120);
    assert!(is_running(&hotel) && is_driven(&hotel));
    assert!(hotel.chaser_place().distance_to(chaser_before) < 0.05);
    assert!(player_moved_m(&hotel) < 0.05);

    // It takes 7.4 s, of which 2.5 have passed.
    hotel.ticks(330);
    assert!(!is_running(&hotel) && !is_driven(&hotel) && !shows_reveal(&hotel));
    assert!(hotel.get::<Camera>(hotel.named("PlayerCamera")).is_active);
    hotel.ticks(120);
    assert!(hotel.chaser_place().distance_to(chaser_before) > 0.5);
    hotel.walk(30);
    assert!(player_moved_m(&hotel) > 0.3);

    let slot = checkpoint_slot();
    hotel.world.send_request(LoadGameRequest { slot });
    hotel.ticks(30);
    assert!(hotel.is_in(HorrorState::Playing));
    let start = hotel.named("ChaserStart");
    let run = hotel.world.get::<SequencePlayerRuntime>(start);
    assert!(run.is_none_or(|run| !run.is_running()));
}

#[test]
fn a_game_swap_in_the_tick_of_the_first_key_does_not_lose_the_reveal() {
    let mut hotel = Hotel::in_round();
    hotel.stand_and_aim_at(AT_KEY, "OfficeKeyItem");
    hotel.tap_interact();
    let waits = |hotel: &Hotel| {
        let chasers = hotel.world.query::<&Chaser>();
        chasers.iter().any(|chaser| chaser.waits_for_reveal)
    };
    while !waits(&hotel) {
        hotel.ticks(1);
        assert!(hotel.tick() < 1000);
    }
    let dropped = hotel.swap_game(Some(Box::new(HorrorSample))).unwrap();
    assert_eq!(dropped, Vec::<String>::new());
    hotel.ticks(30);
    let start = hotel.named("ChaserStart");
    assert!(hotel.get::<SequencePlayerRuntime>(start).is_running());
    hotel.ticks(450);
    assert!(!waits(&hotel));
}
