use plana_core::Reflect;
use plana_core::json::Json;
use plana_core::reflect::FieldFilter;
use plana_platform::input::KeyCode;
use plana_platform::input_actions::{
    DEFAULT_INPUT_CONTEXT, FREE_FLY_CAMERA_INPUT_CONTEXT, InputActionMap, InputBindingsParams,
    UI_CONFIRM_ACTION, UI_INPUT_CONTEXT,
};

use crate::{holding, id};

const WALK: &str = r#"{"Contexts": {"Walk": {
    "CameraLook": false,
    "Move": {"Forward": ["KeyW"], "Backward": ["KeyS"], "Left": ["KeyA"], "Right": ["KeyD"]},
    "Actions": {"jump": ["Space", "GamepadSouth"]},
    "Axes": {"zoom": {"PositiveKeys": ["Equals"], "NegativeKeys": ["Minus"],
                      "UseAxisResponseExponent": true, "MinValue": -2.0, "MaxValue": 2.0}}
}}}"#;

pub fn patched(text: &str) -> InputBindingsParams {
    let mut bindings = InputBindingsParams::default();
    patch(&mut bindings, text);
    bindings
}
#[track_caller]
fn patch(bindings: &mut InputBindingsParams, text: &str) {
    let json = Json::parse(text.as_bytes()).expect("valid JSON");
    bindings
        .patch(&json, FieldFilter::All)
        .expect("a good patch");
}

#[test]
fn a_patch_adds_a_context_beside_the_engines() {
    let bindings = patched(WALK);
    assert_eq!(bindings.contexts.len(), 4);
    for name in [
        *DEFAULT_INPUT_CONTEXT,
        *FREE_FLY_CAMERA_INPUT_CONTEXT,
        *UI_INPUT_CONTEXT,
    ] {
        assert!(bindings.contexts.contains_key(&name));
    }
    let walk = &bindings.contexts[&id("Walk")];
    assert!(!walk.camera_look);
    let keys = walk.r#move.as_ref().expect("move keys");
    assert_eq!(keys.forward.0, [KeyCode::KeyW]);
    assert_eq!(keys.right.0, [KeyCode::KeyD]);
    assert_eq!(
        bindings.find_action_keys(id("Walk"), id("jump")),
        [KeyCode::Space, KeyCode::GamepadSouth]
    );
    // An action only another context binds is looked up there; an unbound one has no keys.
    assert_eq!(
        bindings.find_action_keys(id("Walk"), *UI_CONFIRM_ACTION),
        [KeyCode::Enter, KeyCode::Space, KeyCode::GamepadSouth]
    );
    assert_eq!(bindings.find_action_keys(id("Walk"), id("not_bound")), []);
    let zoom = &walk.axes[&id("zoom")];
    assert_eq!(zoom.positive_keys.0, [KeyCode::Equals]);
    assert_eq!(zoom.negative_keys.0, [KeyCode::Minus]);
    assert!(zoom.use_axis_response_exponent);
    assert_eq!((zoom.min_value, zoom.max_value), (-2.0, 2.0));
}

#[test]
fn a_context_without_move_keys_is_written_with_null_and_reads_back() {
    let mut bindings = patched(WALK);
    patch(
        &mut bindings,
        r#"{"Contexts": {"Walk": {"Move": null, "Actions": {"crouch": ["KeyC"]}}}}"#,
    );
    let walk = &bindings.contexts[&id("Walk")];
    assert_eq!(walk.r#move, None);
    assert!(
        walk.camera_look,
        "a field the patch leaves out takes its default"
    );
    assert!(!walk.actions.contains_key(&id("jump")));
    assert_eq!(walk.actions[&id("crouch")].0, [KeyCode::KeyC]);

    let saved = bindings.to_json(FieldFilter::Saved);
    assert!(saved.get("Contexts").get("Walk").get("Move").is_null());
    assert_eq!(
        patched(&saved.to_compact_text()).to_json(FieldFilter::Saved),
        saved
    );
}

#[test]
fn a_malformed_patch_is_refused_whole_and_names_the_key() {
    let mut bindings = patched(WALK);
    let before = bindings.clone();
    for (text, named) in [
        ("[1]", "expected JSON object"),
        (r#"{"Bindings": {}}"#, "Bindings"),
        (r#"{"ActiveContext": 4}"#, "ActiveContext"),
        (
            r#"{"Gamepad": {"RadialDeadzone": "big"}}"#,
            "RadialDeadzone",
        ),
        (
            r#"{"Gamepad": {"RadialDeadzone": 2.0}, "Contexts": {}}"#,
            "RadialDeadzone",
        ),
        (r#"{"Contexts": []}"#, "Contexts"),
        (r#"{"Contexts": {"": {}}}"#, "a name cannot be empty"),
        (r#"{"Contexts": {"Walk": 1}}"#, "Walk"),
        (r#"{"Contexts": {"Walk": {"CameraLook": 1}}}"#, "CameraLook"),
        (r#"{"Contexts": {"Walk": {"Colour": 1}}}"#, "Colour"),
        (
            r#"{"Contexts": {"Walk": {"Move": {"Up": ["KeyQ"]}}}}"#,
            "Up",
        ),
        (
            r#"{"Contexts": {"Walk": {"Actions": {"jump": "Space"}}}}"#,
            "jump",
        ),
        (
            r#"{"Contexts": {"Walk": {"Actions": {"jump": ["Spacebar"]}}}}"#,
            r#"unknown KeyCode "Spacebar""#,
        ),
        (
            r#"{"Contexts": {"Walk": {"Axes": {"zoom": {"MinValue": 1.0}}}}}"#,
            "MinValue",
        ),
        (
            r#"{"Contexts": {"Walk": {"Axes": {"zoom": {"MaxValue": -0.5}}}}}"#,
            "MaxValue",
        ),
        (
            r#"{"Contexts": {"Walk": {"Axes": {"zoom": {"Sources": ["LeftTriger"]}}}}}"#,
            "Sources",
        ),
        (
            r#"{"Contexts": {"Walk": {"Axes": {"zoom": {"Speed": 1}}}}}"#,
            "Speed",
        ),
        (
            r#"{"Contexts": {"Walk": {"Actions": {"jump": []}}, "Run": {"Move": 1}}}"#,
            "Move",
        ),
    ] {
        let json = Json::parse(text.as_bytes()).expect("valid JSON");
        let error = bindings.patch(&json, FieldFilter::All).expect_err(text);
        assert!(error.message.contains(named), "{text}: {}", error.message);
        assert_eq!(bindings, before, "{text}");
    }
}

#[test]
fn the_json_schema_describes_the_nested_values() {
    let schema = InputBindingsParams::info().json_schema();
    let contexts = schema.get("properties").get("Contexts");
    assert_eq!(contexts.get("type").as_str(), Some("object"));
    let context = contexts.get("additionalProperties");
    assert_eq!(context.get("title").as_str(), Some("InputContextBindings"));
    let keys = context.get("properties").get("Move").get("anyOf");
    assert_eq!(keys.at(1).get("type").as_str(), Some("null"));
    assert_eq!(keys.at(0).get("title").as_str(), Some("InputMoveBinding"));
    let actions = context.get("properties").get("Actions");
    let names = actions
        .get("additionalProperties")
        .get("items")
        .get("enum")
        .elements();
    for key in ["Space", "F5"] {
        assert!(names.iter().any(|name| name.as_str() == Some(key)), "{key}");
    }
}

#[test]
fn a_game_binds_function_keys_like_any_other_key() {
    let bindings = patched(r#"{"Contexts": {"Default": {"Actions": {"map": ["F1", "F12"]}}}}"#);
    let frame = holding(&[KeyCode::F12]);
    let resolved =
        InputActionMap::default().resolve(&bindings, 1, *DEFAULT_INPUT_CONTEXT, &frame, None);
    assert!(resolved.is_action_down(id("map")));
}

#[test]
fn engine_actions_have_names_that_no_game_action_shares() {
    for (context, bindings) in &InputBindingsParams::default().contexts {
        let prefix = if *context == *UI_INPUT_CONTEXT {
            "ui_"
        } else {
            "fly_"
        };
        for action in bindings.actions.keys() {
            assert!(action.text().starts_with(prefix), "{context}/{action}");
        }
    }
}
