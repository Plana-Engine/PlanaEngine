use std::path::PathBuf;

use plana_platform::known_games::{read_known_games, remember_game};

#[test]
fn the_game_that_was_opened_last_comes_first_and_stands_there_once() {
    let folder = tempfile::tempdir().unwrap();
    let list = folder.path().join("plana/known_games.json");
    assert_eq!(read_known_games(&list), Vec::<PathBuf>::new());
    let [pond, star] = ["pond", "내 별"].map(|name| folder.path().join(name));
    for game in [&pond, &star, &pond] {
        remember_game(&list, game).unwrap();
    }
    assert_eq!(read_known_games(&list), [pond, star]);
}

#[test]
fn a_damaged_list_is_an_empty_one() {
    let folder = tempfile::tempdir().unwrap();
    let list = folder.path().join("known_games.json");
    std::fs::write(&list, "{\"folders\": 3").unwrap();
    assert_eq!(read_known_games(&list), Vec::<PathBuf>::new());
    remember_game(&list, folder.path()).unwrap();
    assert_eq!(read_known_games(&list), [folder.path()]);
}
