//! The launcher and the person's own games. The engine is a script that writes down how it was started.

use std::fs;
use std::path::{Path, PathBuf};
use std::time::{Duration, Instant};

use plana_launcher::my_games::{CODE_TOOLS, ClickedGame, list_my_games};
use plana_launcher::session::{LauncherPhase, ProductMode};
use plana_platform::known_games::KnownGames;

use crate::session::{Engine, put};

const PROJECT: &str = r#"{"name": "star", "display_name": "Star"}"#;
const SCRIPT: &str = r#"#!/bin/sh
echo "$@" >> "$(dirname "$0")/started.txt"
case "$*" in
    *bad_game*) echo "[ERROR][Cli] the game is broken" >&2; exit 1 ;;
    --new-game*) mkdir -p "$2"; echo '{"name": "star", "display_name": "Star"}' > "$2/star.plana" ;;
esac
"#;

/// An installed engine, and a folder for games.
fn install() -> (Engine, PathBuf) {
    let mut engine = Engine::new();
    engine.add_pack("script", &[("plana", SCRIPT)]);
    engine.add_product(CODE_TOOLS, &["rust"]);
    engine.add_pack("rust", &[("rust/bin/cargo", "the compiler")]);
    engine.update();
    let games = engine.folder.path().join("my_games");
    (engine, games)
}

fn read_starts(engine: &Engine, count: usize) -> Vec<String> {
    let file = engine.session.installation().engine_folder();
    let file = file.join("started.txt");
    let start = Instant::now();
    loop {
        let text = fs::read_to_string(&file).unwrap_or_default();
        if text.lines().count() >= count || start.elapsed() > Duration::from_secs(10) {
            return text.lines().map(str::to_owned).collect();
        }
        std::thread::sleep(Duration::from_millis(10));
    }
}

#[test]
fn a_new_game_opens_in_the_editor() {
    let (mut engine, games) = install();
    let folder = games.join("star");
    engine.session.make_game(folder.clone(), "Star".to_owned());
    engine.session.wait_until_idle();
    assert_eq!(engine.state().failure, None);
    let folder = folder.display();
    assert_eq!(
        read_starts(&engine, 2),
        [
            format!("--new-game {folder} --display-name Star"),
            format!("--game {folder} --editor --maximized"),
        ]
    );
}

#[test]
fn the_tools_for_code_come_with_the_first_game_that_has_some() {
    let (mut engine, games) = install();
    let folder = games.join("star");
    put(&folder.join("star.plana"), PROJECT);
    let compiler = engine.session.installation().engine_folder();
    let compiler = compiler.join("rust/bin/cargo");
    engine.session.open_game(folder.clone(), ProductMode::Play);
    engine.session.wait_until_idle();
    assert!(!compiler.exists());

    put(&folder.join("Cargo.toml"), "");
    engine.session.open_game(folder.clone(), ProductMode::Play);
    engine.session.wait_until_idle();
    assert_eq!(engine.state().failure, None);
    assert!(compiler.exists());
    let start = format!("--game {} --window --maximized", folder.display());
    assert_eq!(read_starts(&engine, 2), [start.clone(), start]);
}

#[test]
fn a_package_goes_into_a_new_folder() {
    let (mut engine, games) = install();
    let folder = games.join("star");
    put(&folder.join("star.plana"), PROJECT);
    let chosen = engine.folder.path().join("packages");
    fs::create_dir_all(chosen.join("star")).unwrap();
    engine.session.package_game(folder, chosen.clone());
    engine.session.wait_until_idle();
    assert_eq!(engine.state().failure, None);
    let package = chosen.join("star_2");
    assert_eq!(engine.session.take_made_package(), Some(package));
    assert_eq!(engine.session.take_made_package(), None);
}

#[test]
fn what_the_engine_says_is_wrong_is_shown() {
    let (mut engine, games) = install();
    let folder = games.join("bad_game");
    engine.session.make_game(folder, "Bad".to_owned());
    engine.session.wait_until_idle();
    let state = engine.state();
    assert_eq!(state.phase, LauncherPhase::Ready);
    assert_eq!(state.failure.unwrap().message, "the game is broken");

    engine.session.open_game(games, ProductMode::Edit);
    engine.session.wait_until_idle();
    let failure = engine.state().failure.unwrap();
    assert!(failure.message.contains("holds no .plana file"));
}

#[test]
fn a_game_that_cannot_start_says_why() {
    let (mut engine, games) = install();
    let folder = games.join("bad_game");
    put(&folder.join("star.plana"), PROJECT);
    engine.session.open_game(folder, ProductMode::Play);
    engine.session.wait_until_idle();
    assert_eq!(engine.state().failure, None);
    let start = Instant::now();
    while !engine.session.refresh_engine_running() {
        assert!(start.elapsed() < Duration::from_secs(10));
        std::thread::sleep(Duration::from_millis(10));
    }
    assert_eq!(
        engine.state().failure.unwrap().message,
        "the game is broken"
    );
    assert!(!engine.session.refresh_engine_running());
}

#[test]
fn a_folder_with_a_broken_project_is_no_game() {
    let folder = tempfile::tempdir().unwrap();
    let known = KnownGames {
        list_file: folder.path().join("known_games.json"),
        usual_folders: vec![folder.path().join("games")],
    };
    assert_eq!(list_my_games(&known), []);
    put(&folder.path().join("games/broken/broken.plana"), "{");
    put(&folder.path().join("games/star/star.plana"), PROJECT);
    let listed = list_my_games(&known);
    let names: Vec<_> = listed.iter().map(|game| &*game.display_name).collect();
    assert_eq!(names, ["Star"]);
}

#[test]
fn a_clicked_game_is_taken_once() {
    let folder = tempfile::tempdir().unwrap();
    let clicked = ClickedGame {
        file: folder.path().join("launcher/clicked_game.txt"),
    };
    assert_eq!(clicked.take(), None);
    clicked.leave(Path::new("/games/pond/pond.plana")).unwrap();
    clicked.leave(Path::new("/games/내 별/star.plana")).unwrap();
    assert_eq!(clicked.take(), Some(PathBuf::from("/games/내 별")));
    assert_eq!(clicked.take(), None);
}
