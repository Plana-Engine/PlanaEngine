use plana_core::json::Json;
use plana_core::json_library::JsonDocument;
use plana_particles::Effect;
use plana_particles::patch::{patch, revert, to_keyed};
use plana_particles::sections;

use crate::json;

fn sparks() -> Json {
    json(
        r#"{"schema_version": 1, "emitters": [
            {"name": "sparks", "max_particles": 64, "spawn": {"rate_per_sec": 60.0},
             "init": [
                {"type": "Lifetime", "sec": 0.5},
                {"type": "ConeVelocity", "half_angle_deg": 20.0, "speed_mps": 2.0},
                {"type": "Size", "m": 0.2}],
             "render": {"type": "Sprite", "blend_mode": "Additive", "emissive_nits": 500.0}},
            {"name": "smoke", "spawn": {"rate_per_sec": 10.0},
             "init": [{"type": "Lifetime", "sec": 1.0}, {"type": "Size", "m": 0.3}],
             "render": {"type": "Sprite"}}]}"#,
    )
}

/// The effect after a patch of its emitters, which is a valid effect.
#[track_caller]
fn patched(effect: &Json, emitters: &str) -> Json {
    let change = json(&format!(r#"{{"emitters": {emitters}}}"#));
    let result = patch(effect, &change).unwrap_or_else(|error| panic!("{}", error.message));
    if let Err(error) = Effect::parse(&result, "effect") {
        panic!("{}", error.message);
    }
    result
}
fn refusal(emitters: &str) -> String {
    let change = json(&format!(r#"{{"emitters": {emitters}}}"#));
    let error = patch(&sparks(), &change).expect_err("the patch is wrong");
    error.message
}
fn emitter(effect: &Json, name: &str) -> Json {
    to_keyed(effect)["emitters"][name].clone()
}
fn order(effect: &Json) -> Json {
    to_keyed(effect)["emitter_order"].clone()
}

#[test]
fn a_given_value_replaces_the_old_one_and_the_rest_stays() {
    let changed = patched(
        &sparks(),
        r#"{"sparks": {"spawn": {"rate_per_sec": 120.0}, "init": {"Size": {"m": 0.4}}}}"#,
    );
    let sparks = emitter(&changed, "sparks");
    assert_eq!(sparks["spawn"]["rate_per_sec"], Json::from(120.0));
    assert_eq!(sparks["init"]["Size"]["m"], Json::from(0.4));
    assert_eq!(sparks["init"]["ConeVelocity"]["speed_mps"], Json::from(2.0));
}

#[test]
fn emitters_and_modules_are_added_changed_and_removed_by_name() {
    let changed = patched(
        &sparks(),
        r#"{"smoke": null, "embers": {},
            "sparks": {"init": {"Size": null}, "update": {"Drag": {}, "Dissolve": {}}}}"#,
    );
    assert_eq!(order(&changed), json(r#"["sparks", "embers"]"#));
    let sparks = emitter(&changed, "sparks");
    assert!(!sparks["init"].contains("Size"));
    assert_eq!(sparks["update"]["Drag"]["per_sec"], Json::from(1.0));
    assert!(emitter(&changed, "embers")["init"].contains("Lifetime"));

    let ribbon = patched(&changed, r#"{"sparks": {"render": {"type": "Ribbon"}}}"#);
    let ribbon = emitter(&ribbon, "sparks");
    assert_eq!(ribbon["render"]["emissive_nits"], Json::from(500.0));
    assert!(ribbon["update"].contains("Drag"));
    assert!(!ribbon["update"].contains("Dissolve"));
}

#[test]
fn every_module_and_option_can_be_added_with_its_starting_values() {
    let mut effect = patched(&sparks(), r#"{"embers": {}}"#);
    let schema = sections::json_schema();
    for list in ["init", "update"] {
        for name in schema[list].members().keys() {
            effect = patched(
                &effect,
                &format!(r#"{{"embers": {{"{list}": {{"{name}": {{}}}}}}}}"#),
            );
        }
    }
    for option in schema["render_options"].members().keys() {
        effect = patched(
            &effect,
            &format!(r#"{{"embers": {{"render": {{"{option}": {{}}}}}}}}"#),
        );
    }
    let embers = emitter(&effect, "embers");
    let added = embers["update"].members().len();
    assert_eq!(added, schema["update"].members().len());
    for kind in schema["render"].members().keys() {
        patched(
            &effect,
            &format!(r#"{{"sparks": {{"render": {{"type": "{kind}"}}}}}}"#),
        );
    }
}

#[test]
fn an_emitter_is_renamed_or_copied_and_a_new_one_glows_like_its_effect() {
    let changed = patched(
        &sparks(),
        r#"{"sparks_2": {"copy_of": "sparks"}, "smoke": {"name": "fumes"}, "dust": {}}"#,
    );
    assert_eq!(
        order(&changed),
        json(r#"["sparks", "fumes", "dust", "sparks_2"]"#)
    );
    assert_eq!(emitter(&changed, "sparks_2"), emitter(&changed, "sparks"));
    let dust = emitter(&changed, "dust");
    assert_eq!(dust["render"]["emissive_nits"], Json::from(1000.0));

    let dark = patched(&sparks(), r#"{"sparks": null}"#);
    let dark = patched(&dark, r#"{"dust": {}}"#);
    assert!(!emitter(&dark, "dust")["render"].contains("emissive_nits"));
}

#[test]
fn a_patch_of_something_that_is_not_there_is_refused() {
    assert_eq!(refusal(r#"{"fog": null}"#), "no emitter 'fog'");
    assert_eq!(
        refusal(r#"{"x": {"copy_of": "fog"}}"#),
        "no emitter 'fog' to copy"
    );
    let no_module = refusal(r#"{"sparks": {"update": {"Drag": null}}}"#);
    assert!(no_module.contains("sparks"), "{no_module}");
    assert!(no_module.contains("no 'Drag' module in 'update'"));
    assert!(refusal("[]").contains("must be an object"));
    assert!(refusal(r#"{"sparks": 3}"#).contains("must be an object"));
    assert!(refusal(r#"{"sparks": {"render": 3}}"#).contains("must be an object"));
}

#[test]
fn taking_back_an_older_edit_keeps_the_newer_ones() {
    let before = sparks();
    let after = patched(
        &before,
        r#"{"sparks": {"spawn": {"rate_per_sec": 120.0}, "init": {"Size": {"m": 0.4}}}}"#,
    );
    let now = patched(
        &after,
        r#"{"sparks": {"max_particles": 32, "init": {"Rotation": {}}}}"#,
    );
    let now = patched(&now, r#"{"embers": {}}"#);

    let reverted = revert(&before, &after, &now);
    Effect::parse(&reverted, "effect").expect("it is still an effect");
    let sparks = emitter(&reverted, "sparks");
    assert_eq!(sparks["spawn"]["rate_per_sec"], Json::from(60.0));
    assert_eq!(sparks["init"]["Size"]["m"], Json::from(0.2));
    assert_eq!(sparks["max_particles"], Json::from(32));
    assert!(sparks["init"].contains("Rotation"));
    assert_eq!(order(&reverted), json(r#"["sparks", "smoke", "embers"]"#));

    assert_eq!(revert(&before, &after, &after), before);
    assert_eq!(revert(&before, &before, &now), now);
}

#[test]
fn the_schema_tells_limits_defaults_and_where_a_section_fits() {
    let schema = sections::json_schema();
    let bounce = schema["update"]["DepthCollision"]["properties"]["bounce"].clone();
    assert_eq!(bounce["minimum"], Json::from(0.0));
    assert_eq!(bounce["maximum"], Json::from(1.0));
    assert!((bounce["default"].as_f64().unwrap_or(0.0) - 0.3).abs() < 1e-6);
    let dissolve = &schema["update"]["Dissolve"];
    assert_eq!(dissolve["renderers"], json(r#"["Sprite"]"#));
    assert!(dissolve["starts_with"].contains("texture"));
    assert!(schema["emitter"]["properties"].contains("max_particles"));
    assert_eq!(schema["render"].members().len(), 4);
}
