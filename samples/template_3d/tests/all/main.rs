//! The empty game as a player plays it.

mod replays;
mod system_order;

use plana_core::input::KeyCode;
use plana_core::string_id::StringId;
use plana_core::ui_control::UiControlValue;
use plana_gameplay::player::Players;
use plana_gameplay::ui::UiActionRequest;
use plana_physics::character::CharacterMovement;
use plana_playtest::{Held, Playtest};
use plana_world::prefab::Prefab;
use template_3d::Template3d;

#[test]
fn the_player_starts_at_the_player_start_and_walks() {
    let mut play = Playtest::new(Box::new(Template3d));
    play.ticks(1);
    let players = Players::of(&play.world);
    let player = players.in_slot(0).expect("a player joined");
    let character = players.controlled_by(player).expect("it has a character");
    assert_eq!(
        play.get::<Prefab>(character).path.as_str(),
        "game://prefabs/player_character.prefab.json"
    );
    assert!(play.world.has::<CharacterMovement>(character));

    play.hold(60, Held::FORWARD);
    let place = play.position(character);
    assert!(place.z < -0.5 && place.y > -0.1, "{place:?}");
}

fn press_menu_key(play: &mut Playtest) {
    let held = Held {
        keys: &[KeyCode::Escape],
        ..Held::default()
    };
    play.hold(1, held);
    play.ticks(2);
}

fn choose(play: &mut Playtest, action: &str, value: UiControlValue) {
    play.world.send_request(UiActionRequest {
        action: StringId::new(action),
        value,
        ..UiActionRequest::default()
    });
    play.step_frames(2).unwrap();
}

#[test]
fn the_pause_menu_stops_the_game_sets_the_volume_and_quits() {
    let mut play = Playtest::new(Box::new(Template3d));
    play.ticks(1);
    press_menu_key(&mut play);
    let menu = ["game://ui/pause_menu.ui.json"];
    assert_eq!(play.open_screens(), menu);
    assert_eq!(play.shown_text("volume_text"), "소리 크기 100%");
    choose(&mut play, "pause.set_volume", UiControlValue::Slider(40.0));
    assert_eq!(play.shown_text("volume_text"), "소리 크기 40%");

    choose(&mut play, "pause.resume", UiControlValue::default());
    assert_eq!(play.open_screens(), [""; 0]);
    press_menu_key(&mut play);
    press_menu_key(&mut play);
    assert_eq!(play.open_screens(), [""; 0], "the menu key closes it too");

    press_menu_key(&mut play);
    choose(&mut play, "pause.quit", UiControlValue::default());
    assert!(play.platform().should_quit());
}

#[test]
fn every_json_file_of_the_game_and_the_engine_is_right() {
    let play = Playtest::new(Box::new(Template3d));
    assert_eq!(play.wrong_content(), [""; 0]);
}
