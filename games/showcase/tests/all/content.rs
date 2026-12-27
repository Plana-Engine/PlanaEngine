use crate::Level;

#[test]
fn every_json_file_of_the_game_and_the_engine_is_right() {
    assert_eq!(Level::start("ui").wrong_content(), [""; 0]);
}
