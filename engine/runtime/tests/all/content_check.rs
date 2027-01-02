//! What `check_content` says about files that the running game would not read.

use std::path::Path;

use plana_core::asset_path::SCENE_SUFFIX;
use plana_core::json::Json;
use plana_core::json_object;
use plana_gameplay::game::Game;
use plana_runtime::runtime::{ContentProblem, Runtime};

use crate::arena::{ARENA, ArenaGame, CAVE, Disk, engine_content, write};

#[test]
fn play_and_packaging_report_the_same_shared_content_problems_as_a_full_check() {
    let disk = Disk::new();
    let mut config = disk.config();
    config.files.content_root = Some(engine_content());
    let runtime = Runtime::new(config, Some(Box::new(ArenaGame))).unwrap();
    runtime.validate_play_content(Some(ARENA)).unwrap();
    let tuning = json_object! { "schema_version": 1, "values": json_object! { "speed_mps": 3.0 } };
    write(&disk.game(), "tuning/hero.json", &tuning);
    write(&disk.game(), "ui/broken.ui.json", &Json::object());
    let full = runtime.check_content();
    let package = runtime.check_package_content();
    let play = runtime.validate_play_content(Some(ARENA)).unwrap_err();
    for path in ["game://tuning/hero.json", "game://ui/broken.ui.json"] {
        let problem = full.problems.iter().find(|item| item.path == path).unwrap();
        assert!(package.problems.contains(problem));
        assert!(
            play.message
                .contains(&format!("{path}: {}", problem.message)),
            "{play}"
        );
    }
    assert!(play.message.contains("repeats its default"));
    assert_eq!(runtime.stats().frames, 0);
}

#[test]
fn play_checks_the_selected_scenes_dependencies_and_packaging_checks_all_levels() {
    let disk = Disk::new();
    let mut config = disk.config();
    config.files.content_root = Some(engine_content());
    let runtime = Runtime::new(config, Some(Box::new(ArenaGame))).unwrap();
    let broken = json_object! { "Transform": Json::object(),
    "Mesh": json_object! { "mesh_asset_path": "game://missing.mesh" } };
    let prefab = crate::arena::file(5, vec![crate::arena::entity(5, "Rock", broken)]);
    write(&disk.game(), "prefabs/rock.prefab.json", &prefab);
    let instance =
        json_object! { "Prefab": json_object! { "path": "game://prefabs/rock.prefab.json" } };
    let scene = crate::arena::file(5, vec![crate::arena::entity(6, "Rock", instance)]);
    write(&disk.game(), "scenes/cave.scene.json", &scene);
    runtime.validate_play_content(Some(ARENA)).unwrap();
    let play = runtime.validate_play_content(Some(CAVE)).unwrap_err();
    assert!(
        play.message.contains("game://prefabs/rock.prefab.json"),
        "{play}"
    );
    assert!(play.message.contains("game://missing.mesh"), "{play}");
    let package = runtime.check_package_content().into_result().unwrap_err();
    assert!(package.message.contains("game://missing.mesh"), "{package}");
}

/// A file of the game, its text, and a part of what is wrong with it.
const WRONG_FILES: &[(&str, &str, &str)] = &[
    ("ui/open.svg", "<svg", "not an SVG image"),
    (
        "ui/photo.svg",
        r#"<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 8 8"><image href="photo.png"/></svg>"#,
        "<image> is not drawn",
    ),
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
        r#"{"schema_version": 5, "screen": "shop", "entities": [{"name": "A", "components": {"Node": {}, "Text": {"key": "shop.titel", "style": "body"}}}]}"#,
        "shop.titel",
    ),
    (
        "ui/coins.ui.json",
        r#"{"schema_version": 5, "screen": "coins", "entities": [{"name": "A", "components": {"Node": {}, "Text": {"key": "shop.coins", "style": "body"}}}]}"#,
        "{count}",
    ),
    (
        "ui/price.ui.json",
        r#"{"schema_version": 5, "screen": "price", "entities": [{"name": "A", "components": {"Node": {}, "Text": {"key": "shop.coins", "args": {"count": 3, "cuont": 3}, "style": "body"}}}]}"#,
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
        "ui/keys.ui.json",
        r#"{"schema_version": 5, "screen": "keys", "entities": [{"name": "Key", "components": {"Node": {}, "InputPrompt": {"action": "ui_confirm"}}}]}"#,
        "'Key': InputPrompt needs ImageNode",
    ),
    (
        "ui/log.ui.json",
        r#"{"schema_version": 5, "screen": "log", "entities": [{"name": "Log", "components": {"Node": {}, "ScrollPosition": {"bar": "scrol"}}}]}"#,
        "'ScrollPosition' bar 'scrol'",
    ),
    (
        "ui/pause.ui.json",
        r#"{"schema_version": 5, "screen": "pause", "entities": [{"name": "A", "components": {"Node": {"widht": "9px"}}}]}"#,
        "widht",
    ),
    (
        "ui/choice.ui.json",
        r#"{"schema_version": 5, "screen": "choice", "entities": [{"name": "Yes", "components": {"Node": {}, "Panel": {}, "Button": {"style": "button"}}}]}"#,
        "a screen with buttons says its input_mode",
    ),
    (
        "ui/greeting.ui.json",
        r#"{"schema_version": 5, "screen": "greeting", "entities": [{"name": "A", "components": {"Node": {}, "Text": {"key": "shop.coins", "args": {"count": "세 "}, "style": "body"}}}]}"#,
        "'A': '세 ' is written into the screen",
    ),
    (
        "prefabs/fire.prefab.json",
        r#"{"schema_version": 5, "entities": [{"name": "Fire", "components": {"Transform": {}, "ParticleEffect": {"effect_path": "game://particles/endless.particle.json", "playback": "Once"}}}]}"#,
        "emitter 'smoke' spawns over time without an end",
    ),
    (
        "scenes/kitchen.scene.json",
        r#"{"schema_version": 5, "entities": [{"name": "Fire", "components": {"Transform": {}, "ParticleEffect": {"effect_path": "game://particles/endless.particle.json", "playback": "Repeat"}}}]}"#,
        "emitter 'smoke' spawns over time without an end",
    ),
    (
        "prefabs/hero.prefab.json",
        r#"{"schema_version": 5, "entities": [{"name": "Hero", "components": {"Transform": {}, "CharacterMovement": {}, "Collider": {}}}]}"#,
        "'Hero': a Collider beside a CharacterMovement",
    ),
    (
        "scenes/hall.scene.json",
        r#"{"schema_version": 5, "entities": [{"name": "Hero", "components": {"Transform": {}, "CharacterMovement": {}, "Collider": {}}}]}"#,
        "'Hero': a Collider beside a CharacterMovement",
    ),
    ("notes.json", "{}", "nothing in the engine reads this file"),
];

#[test]
fn every_wrong_json_file_is_named_with_its_field_and_the_right_ones_are_not() {
    let disk = Disk::new();
    for (path, text, _) in WRONG_FILES {
        if path.ends_with(SCENE_SUFFIX) {
            write(&disk.game(), path, &Json::parse(text.as_bytes()).unwrap());
            continue;
        }
        let path = disk.game().join(path);
        std::fs::create_dir_all(path.parent().unwrap()).unwrap();
        std::fs::write(path, text).unwrap();
    }
    let texts = json_object! { "shop.coins": "동전 {count}개" };
    write(&disk.game(), "localization/ko.json", &texts);
    let endless = Json::parse(
        br#"{"schema_version": 1, "emitters": [{"name": "smoke", "spawn": {"rate_per_sec": 10.0},
            "init": [{"type": "Lifetime", "sec": 1.0}], "render": {"type": "Sprite"}}]}"#,
    );
    write(
        &disk.game(),
        "particles/endless.particle.json",
        &endless.unwrap(),
    );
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
fn the_content_paths_in_the_code_of_the_game_are_checked() {
    let disk = Disk::new();
    let folder = disk.game().parent().unwrap().to_owned();
    let code = r#"
        // The cards lie in game://ui/cards.
        let hum = SoundCuePath::new("engine://audio/hum.soundcue.json");
        let shape = MeshPath::new(
            "engine://primitives/box");
        let scene = ScenePath::new("game://scenes/arena.scene.json");
        let card = format!("game://ui/cards/{name}.png");
        let is_ours = path.starts_with("game://");
        let scene = ScenePath::new("game://scenes/arnea.scene.json");
        let hum = "engine://audio/hum.soundcue.json";
        let shape = MeshPath::new("engine://primitives/bix");
        let icon = format!("engine://ui/{name}.png");
        let floor = PrefabPath::new("engine://editor/prefabs/floor.prefab.json");
    "#;
    std::fs::create_dir_all(folder.join("src/rooms")).unwrap();
    std::fs::create_dir_all(folder.join("tests")).unwrap();
    std::fs::write(folder.join("src/rooms/hall.rs"), code).unwrap();
    std::fs::write(folder.join("tests/all.rs"), r#"open("game://nothing")"#).unwrap();
    let mut config = disk.config();
    let engine_content = Path::new(env!("CARGO_MANIFEST_DIR")).join("../content");
    config.files.content_root = Some(engine_content);
    let engine = Runtime::new(config, Some(Box::new(ArenaGame))).unwrap();
    let of_code = || -> Vec<ContentProblem> {
        let problems = engine.check_content().problems.into_iter();
        problems
            .filter(|problem| problem.path.starts_with("src/"))
            .collect()
    };
    assert_eq!(
        of_code(),
        [],
        "a folder without a Cargo.toml is no game with code"
    );

    std::fs::write(folder.join("Cargo.toml"), "").unwrap();
    let expected = [
        (
            10,
            "write SoundCuePath::new(\"engine://audio/hum.soundcue.json\")",
        ),
        (
            11,
            "no such file or cooked asset (upper and lower case count): 'engine://primitives/bix'",
        ),
        (12, "'engine://ui/' is only the start of a name"),
        (13, "only the Editor has"),
        (9, "'game://scenes/arnea.scene.json'"),
    ];
    let problems = of_code();
    assert_eq!(problems.len(), expected.len(), "{problems:#?}");
    for (problem, (line, message)) in problems.iter().zip(expected) {
        assert_eq!(problem.path, format!("src/rooms/hall.rs:{line}"));
        assert!(problem.message.contains(message), "{}", problem.message);
    }
}

#[test]
fn texts_for_players_in_the_code_of_the_game_are_named() {
    let disk = Disk::new();
    let folder = disk.game().parent().unwrap().to_owned();
    let code =
        "// \"주석\"\nlet a = \"40° — fine\"; // \"주석\"\nlet b = (\"x\", \"다시 도전\");\n";
    std::fs::create_dir_all(folder.join("src")).unwrap();
    std::fs::write(folder.join("Cargo.toml"), "").unwrap();
    std::fs::write(folder.join("src/lib.rs"), code).unwrap();
    let engine = Runtime::new(disk.config(), Some(Box::new(ArenaGame))).unwrap();
    let mut problems = engine.check_content().problems;
    problems.retain(|problem| problem.path.starts_with("src/"));
    let [problem] = &*problems else {
        panic!("{problems:#?}");
    };
    assert_eq!(problem.path, "src/lib.rs:3");
    assert!(
        problem
            .message
            .contains("'다시 도전' is written into the code"),
        "{}",
        problem.message
    );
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
