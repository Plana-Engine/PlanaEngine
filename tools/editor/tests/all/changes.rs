use plana_agent::unsaved::{UnsavedWork, WorkLostBy};
use plana_core::input::KeyCode;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reflect::FieldFilter;
use plana_core::uuid::Uuid;
use plana_editor::panels::EditorChanges;
use plana_render_extract::RenderTuning;

use crate::yard::{FIRST_LAMP, POST, Yard, place, yard};

const CLOTH: &str = "engine://models/toon_test_kit/toon_test_kit.gltf/mat_5";

impl Yard {
    pub fn move_to(&mut self, uuid: &str, x: f64) {
        let components = json_object! { "Transform": place(x, 0.0, 0.0) };
        self.run(
            "entity_patch",
            json_object! { "uuid": uuid, "components": components },
        );
        self.step(1);
    }
    pub fn set_adaptation(&mut self, per_sec: f64) {
        let patch = json_object! { "exposure_adaptation_per_sec": per_sec };
        self.run(
            "tuning_patch",
            json_object! { "domain": "render", "patch": patch },
        );
    }
    pub fn adaptation(&self) -> f32 {
        self.world()
            .tuning::<RenderTuning>()
            .exposure_adaptation_per_sec
    }
    pub fn is_unsaved(&self, uuid: &str) -> bool {
        let edits = self.commands.runtime().scene_edits();
        edits.find(Uuid::parse(uuid).unwrap()).is_some()
    }
    pub fn unsaved(&self) -> UnsavedWork<'_> {
        UnsavedWork::find(self.commands.runtime(), WorkLostBy::Quitting)
    }
    fn changes(&self) -> EditorChanges {
        let editor = self.editor.borrow();
        let view = editor.shell().views().resource::<EditorChanges>();
        view.expect("the Changes page has a view").clone()
    }
}

#[test]
fn a_change_is_saved_picked_and_discarded_by_itself() {
    let mut yard = Yard::new();
    yard.move_to(POST, 1.0);
    yard.move_to(FIRST_LAMP, 3.0);
    assert!(yard.changes().tab.contains('2'));
    yard.click("tab_changes");
    // The rows come by name: the Lamp, then the Post.
    let rows = yard.changes().rows;
    assert_eq!(rows[0].label, "Lamp");
    assert!(
        rows[1].value.contains("Transform.position"),
        "{}",
        rows[1].value
    );

    yard.click("changes_save");
    assert!(!yard.is_unsaved(FIRST_LAMP));
    assert!(yard.is_unsaved(POST));
    yard.click("changes_pick");
    assert_eq!(yard.selected(), [POST]);
    yard.click("changes_discard");
    assert_eq!(yard.x_of(POST), 0.0);
    assert!(yard.changes().none);
    assert!(!yard.shows("changes_save"));

    yard.press(KeyCode::KeyZ, &[KeyCode::LeftControl]);
    assert_eq!(yard.x_of(POST), 1.0);
    yard.click("changes_discard_all");
    assert!(yard.unsaved().is_empty());
    assert_eq!(yard.x_of(FIRST_LAMP), 3.0);
}

#[test]
fn settings_and_materials_are_listed_too() {
    let mut yard = Yard::with_toon_kit(&yard());
    yard.set_adaptation(0.25);
    let hair = json_object! { "role": "Hair" };
    yard.run(
        "material_patch",
        json_object! { "path": CLOTH, "patch": hair },
    );
    yard.step(1);
    yard.click("tab_changes");
    // The setting comes first, then the material.
    yard.click("changes_save");
    assert_eq!(yard.unsaved().tunings, [""; 0]);
    assert_eq!(yard.unsaved().materials, [CLOTH]);
    yard.click("changes_discard");
    assert!(yard.unsaved().is_empty());

    yard.set_adaptation(0.5);
    yard.move_to(POST, 3.0);
    yard.step(1);
    yard.click("changes_discard_all");
    assert!(yard.unsaved().is_empty());
    assert_eq!(yard.adaptation(), 0.25);
    yard.press(KeyCode::KeyZ, &[KeyCode::LeftControl]);
    assert_eq!(yard.x_of(POST), 3.0);
    assert_eq!(yard.adaptation(), 0.5);
}

#[test]
fn a_change_made_after_an_undo_is_listed() {
    let mut yard = Yard::new();
    yard.run("entity_spawn", json_object! { "name": "Fence" });
    yard.step(1);
    yard.click("tab_changes");
    yard.press(KeyCode::KeyZ, &[KeyCode::LeftControl]);
    yard.move_to(POST, 3.0);
    yard.click("changes_discard");
    assert_eq!(yard.x_of(POST), 0.0);
}

#[test]
fn the_line_of_a_deleted_entity_says_how_it_comes_back() {
    let mut yard = Yard::new();
    yard.run("entity_despawn", json_object! { "uuid": POST });
    yard.step(1);
    yard.click("tab_changes");
    yard.click("changes_pick");
    assert!(yard.status().contains("deleted"), "{}", yard.status());
    yard.click("changes_discard");
    yard.find(POST);
}

fn layers(yard: &Yard) -> String {
    let values = yard
        .world()
        .tuning_to_json("physics_layers", FieldFilter::Saved);
    values.to_canonical_text()
}

#[test]
fn a_discard_takes_an_added_layer_away() {
    let mut yard = Yard::new();
    let patch = json_object! { "layers": json_object! { "ghost": Json::object() } };
    yard.run(
        "tuning_patch",
        json_object! { "domain": "physics_layers", "patch": patch },
    );
    yard.step(1);
    assert!(layers(&yard).contains("ghost"));
    assert_eq!(yard.unsaved().tunings, ["physics_layers"]);
    yard.click("tab_changes");
    yard.click("changes_discard");
    assert!(!layers(&yard).contains("ghost"), "{}", yard.status());
    assert!(yard.unsaved().is_empty());
}
