//! The empty game as a player plays it.

use plana_gameplay::player::Players;
use plana_physics::character::CharacterController;
use plana_playtest::{Held, Playtest};
use plana_world::prefab::Prefab;
use template_3d::Template3d;

fn play() -> Playtest {
    Playtest::before_first_tick(Box::new(Template3d), |config| {
        config.scene = Some("game://scenes/main.scene.json".into());
    })
}

#[test]
fn the_player_starts_at_the_player_start_and_walks() {
    let mut play = play();
    play.ticks(1);
    let players = Players::of(&play.world);
    let player = players.in_slot(0).expect("a player joined");
    let character = players.controlled_by(player).expect("it has a character");
    assert_eq!(
        play.get::<Prefab>(character).path.as_str(),
        "game://prefabs/player_character.prefab.json"
    );
    assert!(play.world.has::<CharacterController>(character));

    play.hold(60, Held::FORWARD);
    let place = play.position(character);
    assert!(place.z < -0.5 && place.y > -0.1, "{place:?}");
}

#[test]
fn every_json_file_of_the_game_and_the_engine_is_right() {
    let play = play();
    assert_eq!(play.wrong_content(), [""; 0]);
}
