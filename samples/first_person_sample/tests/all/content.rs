use first_person_sample::FirstPersonSample;
use plana_playtest::Playtest;

#[test]
fn every_json_file_of_the_game_and_the_engine_is_right() {
    let play = Playtest::new(Box::new(FirstPersonSample));
    assert_eq!(play.wrong_content(), [""; 0]);
}
