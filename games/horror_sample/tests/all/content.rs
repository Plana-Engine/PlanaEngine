use horror_sample::HorrorSample;
use plana_playtest::Playtest;

#[test]
fn every_json_file_of_the_game_and_the_engine_is_right() {
    let play = Playtest::new(Box::new(HorrorSample));
    assert_eq!(play.wrong_content(), [""; 0]);
}
