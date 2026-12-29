use plana_core::Reflect;
use plana_core::input::KeyCode;
use plana_core::json::Json;
use plana_core::math::Vec2;
use plana_core::reflect::FieldFilter;
use plana_world::input::actions::{
    DEFAULT_INPUT_CONTEXT, FREE_FLY_CAMERA_INPUT_CONTEXT, InputActionMap, InputActionName as _,
    InputBindingsParams, InputMouseMode, UI_INPUT_CONTEXT, UiInputAction,
};

use crate::{holding, id};

const WALK: &str = r#"{"contexts": {"Walk": {
    "mouse_mode": "Locked",
    "axes_2d": {"move": {"up": ["KeyW"], "down": ["KeyS"], "left": ["KeyA"], "right": ["KeyD"]}},
    "actions": {"jump": ["Space", "GamepadSouth"]},
    "axes": {"zoom": {"positive_keys": ["Equals"], "negative_keys": ["Minus"],
                      "use_axis_response_exponent": true, "min_value": -2.0, "max_value": 2.0}}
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
    assert_eq!(walk.mouse_mode, InputMouseMode::Locked);
    let keys = &walk.axes_2d[&id("move")];
    assert_eq!(keys.up.0, [KeyCode::KeyW]);
    assert_eq!(keys.right.0, [KeyCode::KeyD]);
    assert_eq!(
        bindings.find_action_keys(id("Walk"), id("jump")),
        [KeyCode::Space, KeyCode::GamepadSouth]
    );
    // An action only another context binds is looked up there; an unbound one has no keys.
    assert_eq!(
        bindings.find_action_keys(id("Walk"), UiInputAction::UiConfirm.id()),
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
fn a_patch_of_a_context_keeps_what_it_does_not_name_and_an_empty_list_takes_keys_away() {
    let mut bindings = patched(WALK);
    patch(
        &mut bindings,
        r#"{"contexts": {"Walk": {"axes_2d": {"move": {"up": []}}, "actions": {"crouch": ["KeyC"]}}}}"#,
    );
    let walk = &bindings.contexts[&id("Walk")];
    let walks = &walk.axes_2d[&id("move")];
    assert_eq!(
        (&walks.up.0[..], &walks.down.0[..]),
        (&[][..], &[KeyCode::KeyS][..])
    );
    assert_eq!(walk.mouse_mode, InputMouseMode::Locked);
    assert_eq!(
        walk.actions[&id("jump")].0,
        [KeyCode::Space, KeyCode::GamepadSouth]
    );
    assert_eq!(walk.actions[&id("crouch")].0, [KeyCode::KeyC]);

    patch(
        &mut bindings,
        r#"{"contexts": {"Walk": {"actions": {"jump": []}}, "Ui": {"actions": {"ui_confirm": ["KeyF"]}}}}"#,
    );
    assert_eq!(bindings.find_action_keys(id("Walk"), id("jump")), []);
    let menu = &bindings.contexts[&*UI_INPUT_CONTEXT].actions;
    assert_eq!(menu[&UiInputAction::UiConfirm.id()].0, [KeyCode::KeyF]);
    assert_eq!(
        menu[&UiInputAction::UiUp.id()],
        InputBindingsParams::default().contexts[&*UI_INPUT_CONTEXT].actions
            [&UiInputAction::UiUp.id()]
    );

    let saved = bindings.to_json(FieldFilter::Saved);
    assert!(saved["contexts"]["Walk"]["axes_2d"].contains("move"));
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
        (r#"{"bindings": {}}"#, "bindings"),
        (r#"{"active_context": 4}"#, "active_context"),
        (
            r#"{"gamepad": {"radial_deadzone": "big"}}"#,
            "radial_deadzone",
        ),
        (
            r#"{"gamepad": {"radial_deadzone": 2.0}, "contexts": {}}"#,
            "radial_deadzone",
        ),
        (r#"{"contexts": []}"#, "contexts"),
        (r#"{"contexts": {"": {}}}"#, "a name cannot be empty"),
        (r#"{"contexts": {"Walk": 1}}"#, "Walk"),
        (r#"{"contexts": {"Walk": {"mouse_mode": 1}}}"#, "mouse_mode"),
        (r#"{"contexts": {"Walk": {"colour": 1}}}"#, "colour"),
        (
            r#"{"contexts": {"Walk": {"axes_2d": {"move": {"forward": ["KeyQ"]}}}}}"#,
            "forward",
        ),
        (
            r#"{"contexts": {"Walk": {"actions": {"jump": "Space"}}}}"#,
            "jump",
        ),
        (
            r#"{"contexts": {"Walk": {"actions": {"jump": ["Spacebar"]}}}}"#,
            r#"unknown KeyCode "Spacebar""#,
        ),
        (
            r#"{"contexts": {"Walk": {"axes": {"zoom": {"min_value": 1.0}}}}}"#,
            "min_value",
        ),
        (
            r#"{"contexts": {"Walk": {"axes": {"zoom": {"max_value": -0.5}}}}}"#,
            "max_value",
        ),
        (
            r#"{"contexts": {"Walk": {"axes": {"zoom": {"sources": ["LeftTriger"]}}}}}"#,
            "sources",
        ),
        (
            r#"{"contexts": {"Walk": {"axes": {"zoom": {"speed": 1}}}}}"#,
            "speed",
        ),
        (
            r#"{"contexts": {"Walk": {"actions": {"jump": []}}, "Run": {"axes_2d": 1}}}"#,
            "axes_2d",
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
    let contexts = &schema["properties"]["contexts"];
    assert_eq!(contexts["type"].as_str(), Some("object"));
    let context = &contexts["additionalProperties"];
    assert_eq!(context["title"].as_str(), Some("InputContextBindings"));
    let axis = &context["properties"]["axes_2d"]["additionalProperties"];
    assert_eq!(axis["title"].as_str(), Some("InputAxis2dBinding"));
    let actions = &context["properties"]["actions"];
    let names = actions["additionalProperties"]["items"]["enum"].elements();
    for key in ["Space", "F5"] {
        assert!(names.iter().any(|name| name.as_str() == Some(key)), "{key}");
    }
}

#[test]
fn a_game_binds_function_keys_like_any_other_key() {
    let bindings = patched(r#"{"contexts": {"Default": {"actions": {"map": ["F1", "F12"]}}}}"#);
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

#[test]
fn a_game_cannot_use_the_keys_of_the_editor_camera() {
    let bindings = InputBindingsParams::default();
    let fly_up = id("fly_up");
    assert!(bindings.check_action_name(fly_up).is_err());
    assert!(bindings.check_name_of_keys(fly_up).is_err());
    assert_eq!(
        bindings.find_action_keys(*DEFAULT_INPUT_CONTEXT, fly_up),
        []
    );
    let frame = holding(&[KeyCode::KeyE, KeyCode::KeyW]);
    let mut map = InputActionMap::default();
    let resolved = map.resolve(&bindings, 1, *FREE_FLY_CAMERA_INPUT_CONTEXT, &frame, None);
    assert_eq!(resolved.active_context, *DEFAULT_INPUT_CONTEXT);
    assert!(!resolved.has_action(fly_up) && !resolved.is_action_down(fly_up));
    assert_eq!(resolved.axis_2d(id("fly_move")), Vec2::ZERO);
}
