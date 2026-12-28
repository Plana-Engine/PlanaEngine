use plana_ai::behavior::{BehaviorCondition, BehaviorDescription};
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::json_library::JsonDocument;
use plana_core::string_id::StringId;

use crate::behavior::WATCHER;

fn parse(text: &str) -> Result<BehaviorDescription> {
    let root = Json::parse(text.as_bytes()).unwrap();
    BehaviorDescription::parse(&root, "test.behavior.json")
}

#[test]
fn a_behavior_file_is_read() {
    let watcher = parse(WATCHER).unwrap();
    assert_eq!(watcher.initial_state.text(), "patrol");
    assert_eq!(watcher.transitions.len(), 5);
    assert_eq!(
        watcher.transitions[1].when,
        BehaviorCondition::Event(StringId::new("calm"))
    );
    assert_eq!(
        watcher.transitions[2].when,
        BehaviorCondition::NotSeenFor { after_sec: 0.5 }
    );
}

#[test]
fn a_behavior_file_that_cannot_run_is_refused_with_the_reason() {
    for (rest, reason) in [
        (
            r#""schema_version": 2, "initial_state": "a""#,
            "schema_version",
        ),
        (
            r#""schema_version": 1, "initial_state": """#,
            "initial_state",
        ),
        (
            r#""schema_version": 1, "initial_state": "a", "states": []"#,
            "states",
        ),
    ] {
        let error = parse(&format!("{{{rest}}}")).unwrap_err().message;
        assert!(error.contains(reason), "{error}");
    }
    let way = r#"{"from": "a", "to": "b", "when": "Arrived"}"#;
    for (transitions, reason) in [
        (r#"{"from": "a", "to": "b", "when": "Sees"}"#, "Sees"),
        (r#"{"from": "a", "when": "Arrived"}"#, "to"),
        (
            r#"{"from": "a", "to": "", "when": "Arrived"}"#,
            "From and To",
        ),
        (
            r#"{"from": "a", "to": "b", "when": "TimeInState", "after_sec": -1}"#,
            "after_sec",
        ),
        (
            r#"{"from": "a", "to": "b", "when": "Arrived", "after_sec": 2}"#,
            "after_sec",
        ),
        (r#"{"from": "a", "to": "b", "when": "Event"}"#, "event"),
        (
            r#"{"from": "a", "to": "b", "when": "Arrived", "event": "x"}"#,
            "event",
        ),
        (
            &format!(r#"{way}, {{"from": "old", "to": "a", "when": "Arrived"}}"#),
            "no transition leads to state 'old'",
        ),
    ] {
        let file = format!(
            r#"{{"schema_version": 1, "initial_state": "a", "transitions": [{transitions}]}}"#
        );
        let error = parse(&file).unwrap_err().message;
        assert!(error.contains(reason), "{error}");
    }
}
