use plana_core::json::Json;
use plana_particles::Effect;
use plana_particles::patch::{patch, revert, to_keyed};
use plana_particles::sections;
use plana_platform::json_library::JsonDocument;

use crate::json;

fn sparks() -> Json {
    json(
        r#"{"SchemaVersion": 1, "Emitters": [
            {"Name": "sparks", "MaxParticles": 64, "Spawn": {"RatePerSec": 60.0},
             "Init": [
                {"Type": "Lifetime", "Sec": 0.5},
                {"Type": "ConeVelocity", "HalfAngleDeg": 20.0, "SpeedMps": 2.0},
                {"Type": "Size", "M": 0.2}],
             "Render": {"Type": "Sprite", "BlendMode": "Additive", "EmissiveNits": 500.0}},
            {"Name": "smoke", "Spawn": {"RatePerSec": 10.0},
             "Init": [{"Type": "Lifetime", "Sec": 1.0}, {"Type": "Size", "M": 0.3}],
             "Render": {"Type": "Sprite"}}]}"#,
    )
}

/// The effect after a patch of its emitters, which is a valid effect.
#[track_caller]
fn patched(effect: &Json, emitters: &str) -> Json {
    let change = json(&format!(r#"{{"Emitters": {emitters}}}"#));
    let result = patch(effect, &change).unwrap_or_else(|error| panic!("{}", error.message));
    if let Err(error) = Effect::parse(&result, "effect") {
        panic!("{}", error.message);
    }
    result
}
fn refusal(emitters: &str) -> String {
    let change = json(&format!(r#"{{"Emitters": {emitters}}}"#));
    let error = patch(&sparks(), &change).expect_err("the patch is wrong");
    error.message
}
fn emitter(effect: &Json, name: &str) -> Json {
    to_keyed(effect).get("Emitters").get(name).clone()
}
fn order(effect: &Json) -> Json {
    to_keyed(effect).get("EmitterOrder").clone()
}

#[test]
fn a_given_value_replaces_the_old_one_and_the_rest_stays() {
    let changed = patched(
        &sparks(),
        r#"{"sparks": {"Spawn": {"RatePerSec": 120.0}, "Init": {"Size": {"M": 0.4}}}}"#,
    );
    let sparks = emitter(&changed, "sparks");
    assert_eq!(*sparks.get("Spawn").get("RatePerSec"), Json::from(120.0));
    assert_eq!(*sparks.get("Init").get("Size").get("M"), Json::from(0.4));
    assert_eq!(
        *sparks.get("Init").get("ConeVelocity").get("SpeedMps"),
        Json::from(2.0)
    );
}

#[test]
fn emitters_and_modules_are_added_changed_and_removed_by_name() {
    let changed = patched(
        &sparks(),
        r#"{"smoke": null, "embers": {},
            "sparks": {"Init": {"Size": null}, "Update": {"Drag": {}, "Dissolve": {}}}}"#,
    );
    assert_eq!(order(&changed), json(r#"["sparks", "embers"]"#));
    let sparks = emitter(&changed, "sparks");
    assert!(!sparks.get("Init").contains("Size"));
    assert_eq!(
        *sparks.get("Update").get("Drag").get("PerSec"),
        Json::from(1.0)
    );
    assert!(emitter(&changed, "embers").get("Init").contains("Lifetime"));

    let ribbon = patched(&changed, r#"{"sparks": {"Render": {"Type": "Ribbon"}}}"#);
    let ribbon = emitter(&ribbon, "sparks");
    assert_eq!(*ribbon.get("Render").get("EmissiveNits"), Json::from(500.0));
    assert!(ribbon.get("Update").contains("Drag"));
    assert!(!ribbon.get("Update").contains("Dissolve"));
}

#[test]
fn every_module_and_option_can_be_added_with_its_starting_values() {
    let mut effect = patched(&sparks(), r#"{"embers": {}}"#);
    let schema = sections::json_schema();
    for list in ["Init", "Update"] {
        for name in schema.get(list).members().keys() {
            effect = patched(
                &effect,
                &format!(r#"{{"embers": {{"{list}": {{"{name}": {{}}}}}}}}"#),
            );
        }
    }
    for option in schema.get("RenderOptions").members().keys() {
        effect = patched(
            &effect,
            &format!(r#"{{"embers": {{"Render": {{"{option}": {{}}}}}}}}"#),
        );
    }
    let embers = emitter(&effect, "embers");
    let added = embers.get("Update").members().len();
    assert_eq!(added, schema.get("Update").members().len());
    for kind in schema.get("Render").members().keys() {
        patched(
            &effect,
            &format!(r#"{{"sparks": {{"Render": {{"Type": "{kind}"}}}}}}"#),
        );
    }
}

#[test]
fn an_emitter_is_renamed_or_copied_and_a_new_one_glows_like_its_effect() {
    let changed = patched(
        &sparks(),
        r#"{"sparks_2": {"CopyOf": "sparks"}, "smoke": {"Name": "fumes"}, "dust": {}}"#,
    );
    assert_eq!(
        order(&changed),
        json(r#"["sparks", "fumes", "dust", "sparks_2"]"#)
    );
    assert_eq!(emitter(&changed, "sparks_2"), emitter(&changed, "sparks"));
    let dust = emitter(&changed, "dust");
    assert_eq!(*dust.get("Render").get("EmissiveNits"), Json::from(1000.0));

    let dark = patched(&sparks(), r#"{"sparks": null}"#);
    let dark = patched(&dark, r#"{"dust": {}}"#);
    assert!(
        !emitter(&dark, "dust")
            .get("Render")
            .contains("EmissiveNits")
    );
}

#[test]
fn a_patch_of_something_that_is_not_there_is_refused() {
    assert_eq!(refusal(r#"{"fog": null}"#), "no emitter 'fog'");
    assert_eq!(
        refusal(r#"{"X": {"CopyOf": "fog"}}"#),
        "no emitter 'fog' to copy"
    );
    let no_module = refusal(r#"{"sparks": {"Update": {"Drag": null}}}"#);
    assert!(no_module.contains("sparks"), "{no_module}");
    assert!(no_module.contains("no 'Drag' module in 'Update'"));
    assert!(refusal("[]").contains("must be an object"));
    assert!(refusal(r#"{"sparks": 3}"#).contains("must be an object"));
    assert!(refusal(r#"{"sparks": {"Render": 3}}"#).contains("must be an object"));
}

#[test]
fn taking_back_an_older_edit_keeps_the_newer_ones() {
    let before = sparks();
    let after = patched(
        &before,
        r#"{"sparks": {"Spawn": {"RatePerSec": 120.0}, "Init": {"Size": {"M": 0.4}}}}"#,
    );
    let now = patched(
        &after,
        r#"{"sparks": {"MaxParticles": 32, "Init": {"Rotation": {}}}}"#,
    );
    let now = patched(&now, r#"{"embers": {}}"#);

    let reverted = revert(&before, &after, &now);
    Effect::parse(&reverted, "effect").expect("it is still an effect");
    let sparks = emitter(&reverted, "sparks");
    assert_eq!(*sparks.get("Spawn").get("RatePerSec"), Json::from(60.0));
    assert_eq!(*sparks.get("Init").get("Size").get("M"), Json::from(0.2));
    assert_eq!(*sparks.get("MaxParticles"), Json::from(32));
    assert!(sparks.get("Init").contains("Rotation"));
    assert_eq!(order(&reverted), json(r#"["sparks", "smoke", "embers"]"#));

    assert_eq!(revert(&before, &after, &after), before);
    assert_eq!(revert(&before, &before, &now), now);
}

#[test]
fn the_schema_tells_limits_defaults_and_where_a_section_fits() {
    let schema = sections::json_schema();
    let bounce = schema
        .get("Update")
        .get("DepthCollision")
        .get("properties")
        .get("Bounce")
        .clone();
    assert_eq!(*bounce.get("minimum"), Json::from(0.0));
    assert_eq!(*bounce.get("maximum"), Json::from(1.0));
    assert!((bounce.get("default").as_f64().unwrap_or(0.0) - 0.3).abs() < 1e-6);
    let dissolve = schema.get("Update").get("Dissolve");
    assert_eq!(*dissolve.get("Renderers"), json(r#"["Sprite"]"#));
    assert!(dissolve.get("StartsWith").contains("Texture"));
    assert!(
        schema
            .get("Emitter")
            .get("properties")
            .contains("MaxParticles")
    );
    assert_eq!(schema.get("Render").members().len(), 4);
}
