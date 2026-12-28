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
        r#"{"SchemaVersion": 5, "Entities": [{"Name": "Lamp", "Components": {"Transform": {"Positoin": [0, 0, 0]}}}]}"#,
        "Positoin",
    ),
    (
        "scenes/yard.scene.json",
        r#"{"SchemaVersion": 5, "Entities": [{"Name": "Lamp", "Components": {"Lihgt": {}}}]}"#,
        "Lihgt",
    ),
    (
        "particles/sparks.particle.json",
        r#"{"SchemaVersion": 1, "Emitters": 3}"#,
        "Emitters",
    ),
    (
        "audio/hit.soundcue.json",
        r#"{"SchemaVersion": 1, "Sounds": ["engine://audio/hum.wav"], "Volme": 1}"#,
        "Volme",
    ),
    (
        "behaviors/guard.behavior.json",
        r#"{"SchemaVersion": 1, "InitialState": "a", "States": 3}"#,
        "States",
    ),
    (
        "sequences/intro.sequence.json",
        r#"{"SchemaVersion": 1, "Tracks": 3}"#,
        "Tracks",
    ),
    (
        "animation/hero.animgraph.json",
        r#"{"Staets": {}}"#,
        "Staets",
    ),
    (
        "ui/hud.ui.json",
        r#"{"SchemaVersion": 5, "Screen": "hud", "Entities": [{"Name": "A", "Components": {"Txt": {}}}]}"#,
        "Txt",
    ),
    (
        "ui/shop.ui.json",
        r#"{"SchemaVersion": 5, "Screen": "shop", "Entities": [{"Name": "A", "Components": {"Text": {"Key": "shop.titel", "Style": "body"}}}]}"#,
        "shop.titel",
    ),
    (
        "ui/coins.ui.json",
        r#"{"SchemaVersion": 5, "Screen": "coins", "Entities": [{"Name": "A", "Components": {"Text": {"Key": "shop.coins", "Style": "body"}}}]}"#,
        "{count}",
    ),
    (
        "ui/price.ui.json",
        r#"{"SchemaVersion": 5, "Screen": "price", "Entities": [{"Name": "A", "Components": {"Text": {"Key": "shop.coins", "Args": {"count": 3, "cuont": 3}, "Style": "body"}}}]}"#,
        "cuont",
    ),
    (
        "localization/fr.json",
        r#"{"shop.coins": "{cuont} pièces"}"#,
        "shop.coins",
    ),
    ("ui/styles.json", r#"{"Txt": {}}"#, "Txt"),
    ("localization/en.json", r#"{"menu.play": 3}"#, "menu.play"),
    (
        "tuning/input_bindngs.json",
        r#"{"SchemaVersion": 1, "Values": {}}"#,
        "game://tuning/input_bindings.json",
    ),
    (
        "tuning/render.json",
        r#"{"SchemaVersion": 1, "Values": {"NoSuch": 1}}"#,
        "NoSuch",
    ),
    (
        "prefabs/crate.prefab.json",
        r#"{"SchemaVersion": 5, "Entities": [{"Name": "Crate", "Components": {"Transform": {}, "Mesh": {"MeshAssetPath": "engine://primitives/Box"}}}]}"#,
        "'engine://primitives/Box'",
    ),
    (
        "audio/step.soundcue.json",
        r#"{"SchemaVersion": 1, "Sounds": ["game://audio/setp.wav"]}"#,
        "'game://audio/setp.wav'",
    ),
    (
        "prefabs/chest.prefab.json",
        r#"{"SchemaVersion": 5, "Entities": [{"Name": "Chest", "Components": {"Transform": {}, "Interactable": {"Actions": [{"Action": "opne"}]}}}]}"#,
        "unknown interaction action 'opne' (known: open); a game adds",
    ),
    (
        "scenes/cellar.scene.json",
        r#"{"SchemaVersion": 5, "Entities": [{"Name": "Lever", "Components": {"Transform": {}, "Interactable": {"Actions": [{"Action": "open", "InputAction": "interct"}]}}}]}"#,
        "unknown input action 'interct'",
    ),
    (
        "ui/hint.ui.json",
        r#"{"SchemaVersion": 5, "Screen": "hint", "Entities": [{"Name": "Key", "Components": {"Node": {}, "ImageNode": {}, "InputPrompt": {"Action": "interct"}}}]}"#,
        "'InputPrompt': unknown input action 'interct'",
    ),
    (
        "ui/log.ui.json",
        r#"{"SchemaVersion": 5, "Screen": "log", "Entities": [{"Name": "Log", "Components": {"Node": {}, "ScrollPosition": {"Bar": "scrol"}}}]}"#,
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
