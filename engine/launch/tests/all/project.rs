use std::path::Path;

use plana_core::json::Json;
use plana_launch::project::GameProject;

const PROJECT: &str = r#"{
    "schema_version": 1, "name": "pond", "display_name": "연못", "default_scene": "game://scenes/pond.scene.json",
    "languages": ["ko", "en"], "default_language": "en", "fixed_tick_hz": 30
}"#;

#[test]
fn a_project_gives_the_game_its_start() {
    let project = GameProject::parse(PROJECT).unwrap();
    assert_eq!(project.name, "pond");
    assert_eq!(project.display_name, "연못");
    assert_eq!(project.default_scene, "game://scenes/pond.scene.json");
    assert_eq!(project.tick_hz, 30);
    assert_eq!(project.languages, ["ko", "en"]);
    assert_eq!(project.default_language, "en");
    assert_eq!(project.ui_reference_width_pixels, 1920);
}

#[test]
fn a_wrong_project_says_what_is_wrong() {
    for (right, wrong, problem) in [
        ("\"name\": \"pond\",", "", "name"),
        ("\"schema_version\": 1", "\"schema_version\": 7", "reads 1"),
        (
            "\"default_language\": \"en\"",
            "\"default_language\": \"fr\"",
            "'fr' is not in 'languages'",
        ),
        ("fixed_tick_hz", "FixdTickHz", "FixdTickHz"),
    ] {
        let error = GameProject::parse(&PROJECT.replace(right, wrong)).unwrap_err();
        assert!(error.message.contains(problem), "{}", error.message);
    }
}

#[test]
fn every_game_has_a_project_with_the_name_of_its_folder() {
    let games = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../samples");
    let mut count = 0;
    let entries = games.read_dir().unwrap().map(Result::unwrap);
    // A checkout keeps the cooked files of a deleted game.
    for game in entries.filter(|entry| entry.path().join("Cargo.toml").is_file()) {
        let project = GameProject::read(&game.path()).unwrap();
        assert_eq!(*project.name, *game.file_name());
        let scene = project.default_scene.strip_prefix("game://").unwrap();
        let scene = std::fs::read(game.path().join("content").join(scene)).unwrap();
        let scene = Json::parse(&scene).unwrap();
        assert_eq!(scene["required_game_module"].as_str(), Some(&*project.name));
        count += 1;
    }
    assert!(count > 0);
}
