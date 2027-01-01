use first_person_sample::FirstPersonSample;
use plana_agent::content_check::check_content;
use plana_core::json::Json;
use plana_gameplay::game::Game;
use showcase::Showcase;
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
        let misspelt = r#"{"schema_version": 1, "title": "Run", "stpes": []}"#;
        std::fs::write(playtests.join("run.playtest.json"), misspelt).unwrap();
        std::fs::write(playtests.join("cut.playtest.json"), "{").unwrap();
        std::fs::write(game.join("notes.json"), "{}").unwrap();
        config.files.game_content_root = Some(game);
    });
    let answer = engine.call("content_check", Json::object()).unwrap();
    assert!(answer["checked_files"].as_u64() >= Some(3));
    let problems = answer["problems"].elements();
    let expected = [
        ("game://notes.json", "nothing in the engine reads this file"),
        ("game://playtests/cut.playtest.json", "parse error"),
        ("game://playtests/run.playtest.json", "stpes"),
    ];
    for (path, message) in expected {
        let found = problems
            .iter()
            .find(|found| found.str_or("path", "") == path);
        let found = found.unwrap_or_else(|| panic!("{path} in {}", answer.to_compact_text()));
        assert!(
            found.str_or("error", "").contains(message),
            "{}",
            found.to_compact_text()
        );
    }
}

#[test]
fn content_checks_validate_nested_commands_before_any_step_runs() {
    let mut engine = TestEngine::with(|config| {
        let game = config
            .files
            .capture_folder
            .as_ref()
            .unwrap()
            .with_file_name("game");
        std::fs::create_dir_all(&game).unwrap();
        for (index, step) in [
            r#"{"do":"Call","tool":"world_qurey"}"#,
            r#"{"do":"Call","tool":"sim_step","params":{"frames":6}}"#,
            r#"{"do":"Call","tool":"world_query","params":{"limti":0}}"#,
            r#"{"do":"Step","duration_sec":0.1,"input":{"actoins":["jump"]}}"#,
            r#"{"do":"Check","check":{"tool":"world_query","params":{"limti":0},"equals":1}}"#,
        ]
        .iter()
        .enumerate()
        {
            let text = format!(
                r#"{{"schema_version":1,"title":"Late typo","steps":[{{"do":"Step","duration_sec":1}},{step}],"goal":[{{"tool":"world_query","path":"/matched_count","at_least":0}}]}}"#
            );
            std::fs::write(game.join(format!("{index}.playtest.json")), text).unwrap();
        }
        config.files.game_content_root = Some(game);
    });
    let answer = engine.call("content_check", Json::object()).unwrap();
    let problems: Vec<_> = answer["problems"]
        .elements()
        .iter()
        .filter(|problem| problem.str_or("path", "").ends_with(".playtest.json"))
        .collect();
    assert_eq!(problems.len(), 5, "{answer:?}");
    for problem in problems {
        let params = plana_core::json_object! { "path": problem["path"].clone() };
        assert!(engine.call("playtest_run", params).is_err());
    }
    assert_eq!(engine.commands.runtime().stats().frames, 0);
}

#[test]
fn the_playtests_of_the_samples_are_right() {
    let samples: [Box<dyn Game>; 3] = [
        Box::new(FirstPersonSample),
        Box::new(ThirdPersonSample),
        Box::new(Showcase),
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
