use plana_playtest::Playtest;
use showcase::Showcase;

#[test]
fn every_json_file_of_the_game_and_the_engine_is_right() {
    let play = Playtest::new(Box::new(Showcase));
    assert_eq!(play.wrong_content(), [""; 0]);
}
