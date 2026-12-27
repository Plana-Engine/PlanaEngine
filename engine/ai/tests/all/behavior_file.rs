use plana_ai::behavior::{BehaviorCondition, BehaviorDescription};
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::string_id::StringId;
use plana_platform::json_library::JsonDocument;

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
            r#""SchemaVersion": 2, "InitialState": "a""#,
            "SchemaVersion",
        ),
        (r#""SchemaVersion": 1, "InitialState": """#, "InitialState"),
        (
            r#""SchemaVersion": 1, "InitialState": "a", "States": []"#,
            "States",
        ),
    ] {
        let error = parse(&format!("{{{rest}}}")).unwrap_err().message;
        assert!(error.contains(reason), "{error}");
    }
    let way = r#"{"From": "a", "To": "b", "When": "Arrived"}"#;
    for (transitions, reason) in [
        (r#"{"From": "a", "To": "b", "When": "Sees"}"#, "Sees"),
        (r#"{"From": "a", "When": "Arrived"}"#, "To"),
        (
            r#"{"From": "a", "To": "", "When": "Arrived"}"#,
            "From and To",
        ),
        (
            r#"{"From": "a", "To": "b", "When": "TimeInState", "AfterSec": -1}"#,
            "AfterSec",
        ),
        (
            r#"{"From": "a", "To": "b", "When": "Arrived", "AfterSec": 2}"#,
            "AfterSec",
        ),
        (r#"{"From": "a", "To": "b", "When": "Event"}"#, "Event"),
        (
            r#"{"From": "a", "To": "b", "When": "Arrived", "Event": "x"}"#,
            "Event",
        ),
        (
            &format!(r#"{way}, {{"From": "old", "To": "a", "When": "Arrived"}}"#),
            "no transition leads to state 'old'",
        ),
    ] {
        let file = format!(
            r#"{{"SchemaVersion": 1, "InitialState": "a", "Transitions": [{transitions}]}}"#
        );
        let error = parse(&file).unwrap_err().message;
        assert!(error.contains(reason), "{error}");
    }
}
