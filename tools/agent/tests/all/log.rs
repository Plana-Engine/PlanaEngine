use log::{error, info, warn};
use plana_core::json::Json;
use plana_core::json_object;

use crate::engine::TestEngine;

fn lines_with<'a>(answer: &'a Json, text: &str) -> Vec<&'a Json> {
    let lines = answer.get("Lines").elements().iter();
    lines
        .filter(|line| line.str_or("Message", "").contains(text))
        .collect()
}

#[test]
fn log_read_gives_the_new_warnings_and_errors() {
    let mut engine = TestEngine::new();
    let read = |engine: &mut TestEngine, params| engine.call("log_read", params).unwrap();
    let start = read(&mut engine, Json::object());
    let after = start.get("LastSequence").clone();

    warn!("a lamp flickers");
    info!("a lamp shines");
    error!(target: "plana_render_extract", "a lamp broke");
    let answer = read(&mut engine, json_object! { "AfterSequence": after.clone() });
    let lamps = lines_with(&answer, "a lamp");
    assert_eq!(lamps.len(), 2, "{answer:?}");
    assert_eq!(lamps[0].get("Level").as_str(), Some("WARN"));
    assert!(lamps[0].str_or("Source", "").starts_with("log.rs:"));
    assert_eq!(lamps[1].get("Category").as_str(), Some("RenderExtract"));

    let answer = read(
        &mut engine,
        json_object! { "AfterSequence": after.clone(), "MinLevel": "info", "Contains": "a lamp", "Limit": 1 },
    );
    assert_eq!(answer.get("Lines").elements().len(), 1);
    assert_eq!(answer.get("Omitted").as_u64(), Some(2));
    let answer = read(
        &mut engine,
        json_object! { "AfterSequence": after, "Category": "RenderExtract", "Contains": "a lamp" },
    );
    assert_eq!(answer.get("Lines").elements().len(), 1);
}

#[test]
fn log_set_level_changes_one_category() {
    let mut engine = TestEngine::new();
    let levels = |answer: Json| answer.get("MinLevels").clone();
    let set = json_object! { "Level": "debug", "Category": "Weather" };
    let after = levels(engine.call("log_set_level", set).unwrap());
    assert_eq!(after.get("Weather").as_str(), Some("debug"));
    assert_eq!(after.get("Default").as_str(), Some("info"));
    let back = json_object! { "Level": "info", "Category": "Weather" };
    let after = levels(engine.call("log_set_level", back).unwrap());
    assert_eq!(after.get("Weather").as_str(), Some("info"));

    for (params, told) in [
        (json_object! { "Level": "loud" }, "loud"),
        (json_object! {}, "Level"),
        (
            json_object! { "Level": "info", "Category": "Wether" },
            "Weather",
        ),
    ] {
        let error = engine.call("log_set_level", params).unwrap_err();
        assert!(error.message.contains(told), "{error}");
    }
}

/// A new module of the engine is one more category.
#[test]
fn every_module_of_the_engine_is_a_known_category() {
    let mut engine = TestEngine::new();
    let modules = concat!(env!("CARGO_MANIFEST_DIR"), "/../../engine");
    for module in std::fs::read_dir(modules).unwrap() {
        let module = module.unwrap().path();
        // The library that games link has all modules and no code of its own.
        if !module.join("Cargo.toml").exists() || module.ends_with("engine_library") {
            continue;
        }
        // Only puts the others together.
        if module.ends_with("engine_library") {
            continue;
        }
        let words = module.file_name().unwrap().to_str().unwrap().split('_');
        let category: String = words
            .map(|word| word[..1].to_uppercase() + &word[1..])
            .collect();
        let read = json_object! { "Category": &category };
        engine
            .call("log_read", read)
            .unwrap_or_else(|error| panic!("{category}: {error}"));
    }
}
