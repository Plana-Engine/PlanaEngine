use first_person_sample::FirstPersonSample;
use horror_sample::HorrorSample;
use plana_agent::content_check::check_content;
use plana_core::json::Json;
use plana_gameplay::game::Game;
use third_person_sample::ThirdPersonSample;

use crate::engine::TestEngine;

#[test]
fn a_wrong_playtest_is_listed_beside_the_other_wrong_files() {
    let mut engine = TestEngine::with(|config| {
        let game = config
            .files
            .capture_folder
            .as_ref()
            .unwrap()
            .with_file_name("game");
        let playtests = game.join("playtests");
        std::fs::create_dir_all(&playtests).unwrap();
        let misspelt = r#"{"SchemaVersion": 1, "Title": "Run", "Stpes": []}"#;
        std::fs::write(playtests.join("run.playtest.json"), misspelt).unwrap();
        std::fs::write(playtests.join("cut.playtest.json"), "{").unwrap();
        std::fs::write(game.join("notes.json"), "{}").unwrap();
        config.files.game_content_root = Some(game);
    });
    let answer = engine.call("content_check", Json::object()).unwrap();
    assert!(answer.get("CheckedFiles").as_u64() >= Some(3));
    let problems = answer.get("Problems").elements();
    let expected = [
        ("game://notes.json", "nothing in the engine reads this file"),
        ("game://playtests/cut.playtest.json", "parse error"),
        ("game://playtests/run.playtest.json", "Stpes"),
    ];
    for (path, message) in expected {
        let found = problems
            .iter()
            .find(|found| found.str_or("Path", "") == path);
        let found = found.unwrap_or_else(|| panic!("{path} in {}", answer.to_compact_text()));
        assert!(
            found.str_or("Error", "").contains(message),
            "{}",
            found.to_compact_text()
        );
    }
}

#[test]
fn the_playtests_of_the_samples_are_right() {
    let samples: [Box<dyn Game>; 3] = [
        Box::new(FirstPersonSample),
        Box::new(ThirdPersonSample),
        Box::new(HorrorSample),
    ];
    for sample in samples {
        let engine = TestEngine::playing(sample, |_| {});
        let problems = check_content(&engine.commands).problems;
        let wrong: Vec<_> = problems
            .iter()
            .filter(|problem| problem.path.ends_with(".playtest.json"))
            .collect();
        assert!(wrong.is_empty(), "{wrong:?}");
    }
}
