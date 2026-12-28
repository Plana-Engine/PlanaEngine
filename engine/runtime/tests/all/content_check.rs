//! What `check_content` says about files that the running game would not read.

use std::path::Path;

use plana_core::json_object;
use plana_gameplay::game::Game;
use plana_runtime::runtime::{ContentProblem, Runtime};

use crate::arena::{ArenaGame, Disk, write};

/// A file of the game, its text, and a part of what is wrong with it.
const WRONG_FILES: &[(&str, &str, &str)] = &[
    ("prefabs/broken.prefab.json", "{", "parse error"),
    (
        "prefabs/lamp.prefab.json",
        r#"{"schema_version": 5, "entities": [{"name": "Lamp", "components": {"Transform": {"positoin": [0, 0, 0]}}}]}"#,
        "positoin",
    ),
    (
        "scenes/yard.scene.json",
        r#"{"schema_version": 5, "entities": [{"name": "Lamp", "components": {"Lihgt": {}}}]}"#,
        "Lihgt",
    ),
    (
        "particles/sparks.particle.json",
        r#"{"schema_version": 1, "emitters": 3}"#,
        "emitters",
    ),
    (
        "audio/hit.soundcue.json",
        r#"{"schema_version": 1, "sounds": ["engine://audio/hum.wav"], "volme": 1}"#,
        "volme",
    ),
    (
        "behaviors/guard.behavior.json",
        r#"{"schema_version": 1, "initial_state": "a", "states": 3}"#,
        "states",
    ),
    (
        "sequences/intro.sequence.json",
        r#"{"schema_version": 1, "tracks": 3}"#,
        "tracks",
    ),
    (
        "animation/hero.animgraph.json",
        r#"{"staets": {}}"#,
        "staets",
    ),
    (
        "ui/hud.ui.json",
        r#"{"schema_version": 5, "screen": "hud", "entities": [{"name": "A", "components": {"Txt": {}}}]}"#,
        "Txt",
    ),
    (
        "ui/shop.ui.json",
        r#"{"schema_version": 5, "screen": "shop", "entities": [{"name": "A", "components": {"Text": {"key": "shop.titel", "style": "body"}}}]}"#,
        "shop.titel",
    ),
    (
        "ui/coins.ui.json",
        r#"{"schema_version": 5, "screen": "coins", "entities": [{"name": "A", "components": {"Text": {"key": "shop.coins", "style": "body"}}}]}"#,
        "{count}",
    ),
    (
        "ui/price.ui.json",
        r#"{"schema_version": 5, "screen": "price", "entities": [{"name": "A", "components": {"Text": {"key": "shop.coins", "args": {"count": 3, "cuont": 3}, "style": "body"}}}]}"#,
        "cuont",
    ),
    (
        "localization/fr.json",
        r#"{"shop.coins": "{cuont} pièces"}"#,
        "shop.coins",
    ),
    ("ui/styles.json", r#"{"txt": {}}"#, "txt"),
    ("localization/en.json", r#"{"menu.play": 3}"#, "menu.play"),
    (
        "tuning/input_bindngs.json",
        r#"{"schema_version": 1, "values": {}}"#,
        "game://tuning/input_bindings.json",
    ),
    (
        "tuning/render.json",
        r#"{"schema_version": 1, "values": {"no_such": 1}}"#,
        "no_such",
    ),
    (
        "prefabs/crate.prefab.json",
        r#"{"schema_version": 5, "entities": [{"name": "Crate", "components": {"Transform": {}, "Mesh": {"mesh_asset_path": "engine://primitives/Box"}}}]}"#,
        "'engine://primitives/Box'",
    ),
    (
        "audio/step.soundcue.json",
        r#"{"schema_version": 1, "sounds": ["game://audio/setp.wav"]}"#,
        "'game://audio/setp.wav'",
    ),
    (
        "prefabs/chest.prefab.json",
        r#"{"schema_version": 5, "entities": [{"name": "Chest", "components": {"Transform": {}, "Interactable": {"actions": [{"action": "opne"}]}}}]}"#,
        "unknown interaction action 'opne' (known: open); a game adds",
    ),
    (
        "scenes/cellar.scene.json",
        r#"{"schema_version": 5, "entities": [{"name": "Lever", "components": {"Transform": {}, "Interactable": {"actions": [{"action": "open", "input_action": "interct"}]}}}]}"#,
        "unknown input action 'interct'",
    ),
    (
        "ui/hint.ui.json",
        r#"{"schema_version": 5, "screen": "hint", "entities": [{"name": "Key", "components": {"Node": {}, "ImageNode": {}, "InputPrompt": {"action": "interct"}}}]}"#,
        "'InputPrompt': unknown input action 'interct'",
    ),
    (
        "ui/log.ui.json",
        r#"{"schema_version": 5, "screen": "log", "entities": [{"name": "Log", "components": {"Node": {}, "ScrollPosition": {"bar": "scrol"}}}]}"#,
        "'ScrollPosition' bar 'scrol'",
    ),
    ("notes.json", "{}", "nothing in the engine reads this file"),
];

#[test]
fn every_wrong_json_file_is_named_with_its_field_and_the_right_ones_are_not() {
    let disk = Disk::new();
    for (path, text, _) in WRONG_FILES {
        let path = disk.game().join(path);
        std::fs::create_dir_all(path.parent().unwrap()).unwrap();
        std::fs::write(path, text).unwrap();
    }
    let texts = json_object! { "shop.coins": "동전 {count}개" };
    write(&disk.game(), "localization/ko.json", &texts);
    let mut config = disk.config();
    let engine_content = Path::new(env!("CARGO_MANIFEST_DIR")).join("../content");
    config.files.content_root = Some(engine_content);
    // So that the wrong tuning file does not stop the start.
    config.hot_reload = true;
    let engine = Runtime::new(config, Some(Box::new(ArenaGame))).unwrap();

    let check = engine.check_content();
    for (path, _, expected) in WRONG_FILES {
        let is_about = |problem: &&ContentProblem| {
            problem.path == format!("game://{path}")
                || (problem.path == "UI styles" && problem.message.contains(path))
        };
        let found = check.problems.iter().find(is_about);
        let found = found.unwrap_or_else(|| panic!("nothing is said about {path}"));
        assert!(
            found.message.contains(expected),
            "{path}: {}",
            found.message
        );
    }
    // What is cooked of the engine depends on the tests that ran before.
    let of_game = |problem: &&ContentProblem| !problem.path.starts_with("engine://");
    assert_eq!(
        check.problems.iter().filter(of_game).count(),
        WRONG_FILES.len(),
        "{:#?}",
        check.problems
    );
    assert!(check.checked_files > WRONG_FILES.len());
}

#[test]
fn local_files_of_the_engine_are_wrong_only_without_a_game() {
    const LOCAL: &str = "engine://local/prefabs/old.prefab.json";
    const SHARED: &str = "engine://prefabs/old.prefab.json";
    let disk = Disk::new();
    for path in ["local/prefabs/old.prefab.json", "prefabs/old.prefab.json"] {
        write(&disk.folder.path().join("engine"), path, &json_object! {});
    }
    let wrong_files = |game: Option<Box<dyn Game>>| -> Vec<String> {
        let mut config = disk.config();
        config.scene = config.scene.filter(|_| game.is_some());
        let engine = Runtime::new(config, game).unwrap();
        let problems = engine.check_content().problems.into_iter();
        let paths = problems.map(|problem| problem.path);
        paths.filter(|path| path.contains("old.prefab")).collect()
    };
    assert_eq!(wrong_files(Some(Box::new(ArenaGame))), [SHARED]);
    assert_eq!(wrong_files(None), [LOCAL, SHARED]);
}
