//! How the person looks at the world is no setting, and a setting is unsaved while it differs from its file.

use plana_agent::unsaved::{UnsavedWork, WorkLostBy};
use serde_json::{Value, json};

use crate::yard::{Yard, to_json};

const NONE: [&str; 0] = [];

/// An engine whose settings, its own and the game's, are in one temporary folder.
fn open(yard: &mut Yard) {
    let content = yard.folder.path().join("game");
    yard.open_with(None, |config| {
        config.files.content_root = Some(content);
        config.hot_reload = true;
    });
}
fn closed() -> Yard {
    let mut yard = Yard::closed_with_prefabs();
    yard.close();
    yard
}
fn opened() -> Yard {
    let mut yard = closed();
    open(&mut yard);
    yard
}

fn file_of(domain: &str) -> String {
    format!("game://tuning/{domain}.json")
}
fn write_file(yard: &Yard, domain: &str, values: &Value) {
    let file = json!({ "schema_version": 1, "values": values });
    yard.write(&file_of(domain), &file);
}
fn patch(yard: &mut Yard, domain: &str, values: &Value) {
    yard.run("tuning_patch", json!({ "domain": domain, "patch": values }));
}
fn save(yard: &mut Yard, domain: &str) {
    yard.run("tuning_save", json!({ "domain": domain }));
}
fn unsaved(yard: &Yard) -> Vec<&'static str> {
    UnsavedWork::find(yard.runtime(), WorkLostBy::Quitting).tunings
}
fn wireframe() -> Value {
    json!({ "visualization_mode": "Wireframe" })
}

#[test]
fn a_saved_setting_that_undo_takes_back_is_unsaved_again() {
    let mut yard = opened();
    patch(
        &mut yard,
        "spring_bone",
        &json!({ "reference_rate_hz": 77.0 }),
    );
    save(&mut yard, "spring_bone");
    assert_eq!(unsaved(&yard), NONE);
    yard.undo();
    assert_eq!(unsaved(&yard), ["spring_bone"]);
    save(&mut yard, "spring_bone");
    assert_eq!(unsaved(&yard), NONE);
    yard.redo();
    assert_eq!(unsaved(&yard), ["spring_bone"]);
}

#[test]
fn how_the_world_is_viewed_is_not_in_the_file_and_never_unsaved() {
    let mut yard = opened();
    patch(&mut yard, "render", &wireframe());
    patch(
        &mut yard,
        "debug_draw",
        &json!({ "physics_colliders": true }),
    );
    assert_eq!(unsaved(&yard), NONE);
    patch(
        &mut yard,
        "render",
        &json!({ "auto_exposure_enabled": false }),
    );
    save(&mut yard, "render");
    let written = yard.read(&file_of("render"));
    let values = json!({ "auto_exposure_enabled": false });
    assert_eq!(written["values"], values);

    // Nor does a file that changes outside switch the view back.
    write_file(&yard, "render", &json!({ "auto_exposure_enabled": true }));
    assert_eq!(yard.reloaded_in_a_frame(), 1);
    let now = yard.tuning("render");
    assert_eq!(now["auto_exposure_enabled"], true);
    assert_eq!(now["visualization_mode"], "Wireframe");
}

#[test]
fn a_changed_view_is_no_step_and_keeps_what_can_be_redone() {
    let mut yard = opened();
    patch(
        &mut yard,
        "spring_bone",
        &json!({ "reference_rate_hz": 77.0 }),
    );
    yard.undo();
    patch(&mut yard, "render", &wireframe());
    assert!(yard.commands().undo_stack().steps().is_empty());
    yard.redo();
    assert_eq!(yard.tuning("spring_bone")["reference_rate_hz"], 77.0);
    assert_eq!(yard.tuning("render")["visualization_mode"], "Wireframe");
}

#[test]
fn a_setting_changed_right_after_a_save_is_not_read_back_from_the_file() {
    let mut yard = closed();
    write_file(&yard, "spring_bone", &json!({ "reference_rate_hz": 20.0 }));
    open(&mut yard);
    patch(
        &mut yard,
        "spring_bone",
        &json!({ "reference_rate_hz": 77.0 }),
    );
    save(&mut yard, "spring_bone");
    patch(
        &mut yard,
        "spring_bone",
        &json!({ "reference_rate_hz": 88.0 }),
    );
    assert_eq!(yard.reloaded_in_a_frame(), 0);
    assert_eq!(yard.tuning("spring_bone")["reference_rate_hz"], 88.0);
}

#[test]
fn a_file_that_cannot_be_read_is_not_replaced_by_a_save() {
    const BROKEN: &str = "<<<<<<< HEAD\n{";
    for is_broken_at_start in [true, false] {
        let mut yard = closed();
        write_file(&yard, "spring_bone", &json!({ "reference_rate_hz": 20.0 }));
        let break_file =
            |yard: &Yard| std::fs::write(yard.file_of(&file_of("spring_bone")), BROKEN).unwrap();
        if is_broken_at_start {
            break_file(&yard);
            open(&mut yard);
        } else {
            open(&mut yard);
            break_file(&yard);
            yard.step(1);
        }
        patch(
            &mut yard,
            "spring_bone",
            &json!({ "reference_rate_hz": 77.0 }),
        );
        yard.refusal("tuning_save", json!({ "domain": "spring_bone" }));
        assert_eq!(yard.read_text(&file_of("spring_bone")), BROKEN);

        write_file(&yard, "spring_bone", &json!({ "max_tail_speed_mps": 99.0 }));
        assert_eq!(yard.reloaded_in_a_frame(), 1);
        save(&mut yard, "spring_bone");
    }
}

#[test]
fn a_reset_goes_back_to_the_values_of_the_file() {
    let mut yard = closed();
    write_file(&yard, "spring_bone", &json!({ "reference_rate_hz": 20.0 }));
    open(&mut yard);
    let as_in_file = yard.tuning("spring_bone");
    let changed = json!({ "reference_rate_hz": 77.0, "max_tail_speed_mps": 99.0 });
    patch(&mut yard, "spring_bone", &changed);
    yard.run("tuning_reset", json!({ "domain": "spring_bone" }));
    assert_eq!(yard.tuning("spring_bone"), as_in_file);
    assert_eq!(unsaved(&yard), NONE);
    yard.undo();
    assert_eq!(yard.tuning("spring_bone")["reference_rate_hz"], 77.0);
}

#[test]
fn a_patch_takes_known_fields_with_values_in_their_range() {
    let mut yard = opened();
    let before = yard.tuning("spring_bone");
    for params in [
        json!({ "domain": "spring_bone", "patch": { "reference_rate_hz": 0.5 } }),
        json!({ "domain": "spring_bone", "reference_rate_hz": 47.0 }),
        json!({ "domain": "spring_bone", "patch": { "values": { "reference_rate_hz": 47.0 } } }),
        json!({ "domain": "no_such", "patch": {} }),
    ] {
        yard.refusal("tuning_patch", params);
    }
    assert_eq!(yard.tuning("spring_bone"), before);
    patch(
        &mut yard,
        "surface_materials",
        &json!({ "ice.friction": 0.05 }),
    );
    let deadzone = json!({ "gamepad": { "radial_deadzone": 0.15 } });
    patch(&mut yard, "input_bindings", &deadzone);
    let refused = yard.refusal("tuning_save", json!({ "domain": "no_such" }));
    assert!(refused.contains("no_such"), "{refused}");
    assert!(to_json(&yard.tuning("input_bindings")).is_object());
}

fn add_driving(yard: &mut Yard) {
    let driving = json!({ "contexts": { "Driving": { "actions": { "brake": ["Space"] } } } });
    yard.run(
        "tuning_patch",
        json!({ "domain": "input_bindings", "patch": driving }),
    );
    assert!(has_driving(yard));
}
fn has_driving(yard: &Yard) -> bool {
    let bindings: Value = yard.tuning("input_bindings");
    assert!(bindings["contexts"]["Default"].is_object());
    bindings["contexts"].get("Driving").is_some()
}

#[test]
fn undo_takes_an_added_input_context_away() {
    let mut yard = Yard::plain();
    assert!(!has_driving(&yard));
    add_driving(&mut yard);
    yard.undo_cleanly();
    assert!(!has_driving(&yard));
}

#[test]
fn a_reset_takes_an_added_input_context_away() {
    let mut yard = Yard::plain();
    assert!(!has_driving(&yard));
    add_driving(&mut yard);
    yard.run("tuning_reset", json!({ "domain": "input_bindings" }));
    assert!(!has_driving(&yard));
}
