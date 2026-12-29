use std::fs;
use std::path::{Path, PathBuf};

use plana_platform::disk::real_path;
use plana_platform::known_games::{KnownGames, PROJECT_FILE};
use tempfile::TempDir;

struct Pc {
    folder: TempDir,
    known: KnownGames,
}

impl Pc {
    fn new() -> Self {
        let folder = tempfile::tempdir().unwrap();
        let known = KnownGames {
            list_file: folder.path().join("user/known_games.json"),
            usual_folders: vec![folder.path().join("PlanaGames")],
        };
        Self { folder, known }
    }

    fn path(&self, game: &str) -> PathBuf {
        real_path(self.folder.path()).join(game)
    }

    fn add_game(&self, game: &str) -> PathBuf {
        let game = self.path(game);
        fs::create_dir_all(&game).unwrap();
        fs::write(game.join(PROJECT_FILE), "{}").unwrap();
        game
    }
}

#[test]
fn games_that_nobody_opened_are_found_too() {
    let pc = Pc::new();
    assert_eq!(pc.known.find(), Vec::<PathBuf>::new());
    let usual = pc.add_game("PlanaGames/usual");
    fs::create_dir_all(pc.path("PlanaGames/no_game")).unwrap();
    let hidden = pc.add_game("work/neighbour");
    assert_eq!(pc.known.find(), [&*usual]);

    let opened = pc.add_game("work/opened");
    pc.known.put_first(&opened).unwrap();
    assert_eq!(pc.known.find(), [opened, usual, hidden]);
}

#[test]
fn only_the_editor_moves_a_game_to_the_front() {
    let pc = Pc::new();
    let [pond, star, mill] = ["a/pond", "b/내 별", "c/mill"].map(|game| pc.add_game(game));
    pc.known.remember(&pond).unwrap();
    pc.known.put_first(&star).unwrap();
    pc.known.remember(&mill).unwrap();
    pc.known.remember(&pond).unwrap();
    assert_eq!(pc.known.find(), [&*star, &*pond, &*mill]);
    pc.known.put_first(&mill).unwrap();
    assert_eq!(pc.known.find(), [mill, star, pond]);
}

#[test]
fn a_game_that_is_gone_is_not_listed() {
    let pc = Pc::new();
    let [pond, star] = ["a/pond", "b/star"].map(|game| pc.add_game(game));
    for game in [&pond, &star] {
        pc.known.remember(game).unwrap();
    }
    fs::remove_dir_all(&pond).unwrap();
    assert_eq!(pc.known.find(), [star]);
}

#[test]
fn a_full_list_takes_the_newest_game() {
    let pc = Pc::new();
    for number in 0..60 {
        let game = pc.add_game(&format!("{number}/game"));
        pc.known.remember(&game).unwrap();
    }
    let games = pc.known.find();
    assert_eq!(games.len(), 50);
    assert_eq!(
        games.last().map(PathBuf::as_path),
        Some(&*pc.path("59/game"))
    );
}

#[test]
fn a_damaged_list_is_an_empty_one() {
    let pc = Pc::new();
    let game: &Path = &pc.add_game("work/star");
    fs::create_dir_all(pc.path("user")).unwrap();
    fs::write(&pc.known.list_file, "{\"folders\": 3").unwrap();
    assert_eq!(pc.known.find(), Vec::<PathBuf>::new());
    pc.known.put_first(game).unwrap();
    assert_eq!(pc.known.find(), [game]);
}
