use std::fs;

use plana_asset::material_rule::MaterialLook;
use plana_core::input::KeyCode;
use plana_core::json::Json;
use plana_core::json_object;
use plana_editor::dialogs::EditorDialog;
use plana_world::components::{MaterialOverride, Mesh};
use plana_world::entity::EntityId;

use crate::imports::yard_with_cooker;
use crate::yard::{POST, TOON_KIT, Yard, entity, scene};

const CLOTH: &str = "mat_5";
const SKIN: &str = "mat_2";

fn material(name: &str) -> String {
    format!("{TOON_KIT}/{name}")
}

/// A box drawn with the material, selected.
fn piece(name: &str) -> Yard {
    let components = json_object! {
        "Transform": Json::object(),
        "Mesh": json_object! { "mesh_asset_path": "engine://primitives/box" },
        "MaterialOverride": json_object! { "material_asset_path": material(name) },
    };
    let mut yard = Yard::with_toon_kit(&scene(vec![entity(POST, "kit_piece", components)]));
    yard.select(&[POST]);
    yard
}

fn roughness(yard: &Yard, name: &str) -> Option<f32> {
    let edited = yard.commands.runtime().material_overrides();
    let edited = edited.get(&material(name))?;
    Some(MaterialLook::of(&edited.record).roughness)
}

/// A search opens every group, and this one leaves the slider of the roughness.
fn search_roughness(yard: &mut Yard) {
    yard.wait_until(|yard| {
        yard.details()
            .rows
            .iter()
            .any(|row| row.label.contains("Materials"))
    });
    yard.search_details("roughn");
    yard.wait_until(|yard| {
        yard.details()
            .rows
            .iter()
            .any(|row| row.label == "Roughness")
    });
}

#[test]
fn a_material_of_the_selected_entity_is_edited_live_and_undone() {
    let mut yard = piece(CLOTH);
    search_roughness(&mut yard);
    let slider = yard.in_row("Roughness", 0.55);
    yard.click_at(slider, &[]);
    let edited = roughness(&yard, CLOTH);
    assert!(edited.is_some());
    assert_eq!(yard.commands.undo_stack().steps().len(), 1);

    yard.press(KeyCode::KeyZ, &[KeyCode::LeftControl]);
    assert_eq!(roughness(&yard, CLOTH), None);
    yard.press(KeyCode::KeyY, &[KeyCode::LeftControl]);
    assert_eq!(roughness(&yard, CLOTH), edited);

    // The entity is drawn with another material now, so the same row edits that one.
    let components = json_object! {
        "MaterialOverride": json_object! { "material_asset_path": material(SKIN) },
    };
    yard.run(
        "entity_patch",
        json_object! { "uuid": POST, "components": components },
    );
    yard.step(2);
    search_roughness(&mut yard);
    yard.click_at(yard.in_row("Roughness", 0.55), &[]);
    assert!(roughness(&yard, SKIN).is_some());
    assert_eq!(roughness(&yard, CLOTH), edited);
}

#[test]
fn a_changed_material_offers_to_be_saved_or_reset() {
    let mut yard = piece(CLOTH);
    search_roughness(&mut yard);
    assert!(
        !yard
            .labels_in("inspector_rows")
            .contains(&"Reset to cooked".to_owned())
    );
    let slider = yard.in_row("Roughness", 0.55);
    yard.click_at(slider, &[]);
    yard.click_at(yard.in_row("Reset to cooked", 0.2), &[]);
    assert_eq!(roughness(&yard, CLOTH), None);

    yard.click_at(slider, &[]);
    let save = "Save to the cook file";
    yard.click_at(yard.in_row(save, 0.2), &[]);
    assert_eq!(yard.commands.runtime().unsaved_material_looks().len(), 0);
    assert!(yard.status().contains(".cook.json"), "{}", yard.status());
    assert!(!yard.labels_in("inspector_rows").contains(&save.to_owned()));
}

#[test]
fn the_materials_of_a_whole_model_are_listed_under_its_parent() {
    let mut yard = Yard::with_toon_kit(&scene(vec![entity(
        POST,
        "kit",
        json_object! {
            "Transform": Json::object(),
            "Mesh": json_object! { "mesh_asset_path": TOON_KIT },
        },
    )]));
    assert!(
        yard.world()
            .get::<MaterialOverride>(yard.find(POST))
            .is_none()
    );
    yard.select(&[POST]);
    // The meshes of the model load one by one, each with its materials.
    yard.wait_until(|yard| {
        let labels = yard.labels_in("inspector_rows");
        let title = labels.iter().find(|label| label.starts_with("Materials"));
        title.is_some_and(|title| !title.contains("(1)"))
    });
}

#[test]
fn a_characters_bones_are_listed_and_another_joint_is_picked() {
    let mut yard = yard_with_cooker();
    let source = concat!(
        env!("CARGO_MANIFEST_DIR"),
        "/../../engine/content/models/ual_mannequin/ual_mannequin.glb"
    );
    let import = json_object! { "source_path": source, "target": "game://models/dummy" };
    yard.run("asset_import", import);
    yard.run(
        "prefab_spawn",
        json_object! { "path": "game://prefabs/dummy.prefab.json" },
    );
    yard.step(2);
    let drawn = yard.world().query::<(EntityId, &Mesh)>();
    let is_dummy = |(_, mesh): &(EntityId, &Mesh)| {
        (mesh.mesh_asset_path.as_deref()).is_some_and(|path| path.contains("dummy"))
    };
    let dummy = drawn
        .iter()
        .find(is_dummy)
        .map(|(entity, _)| entity)
        .unwrap();
    let dummy = yard.world().entities().uuid(dummy).unwrap().to_string();
    yard.select(&[&dummy]);

    yard.search_details("left toes");
    assert_eq!(
        yard.labels_in("inspector_rows"),
        ["Humanoid Bones", "Body", "Left Toes"]
    );
    assert_eq!(yard.row("Left Toes").value, "ball_l");
    yard.click_at(yard.in_row("Left Toes", 0.7), &[]);
    yard.step(1);
    let title = || {
        let editor = yard.editor.borrow();
        let dialog = editor.shell().views().resource::<EditorDialog>();
        dialog.unwrap().title.clone()
    };
    assert_eq!(title(), "Joint for Left Toes");
    yard.type_text("ball_leaf_l");
    yard.click("dialog_confirm");
    assert!(!yard.shows("dialog_box"));
    let file = fs::read(yard.file("game://models/dummy.glb.cook.json")).unwrap();
    let bones = json_object! { "leftToes": "ball_leaf_l" };
    assert_eq!(Json::parse(&file).unwrap()["humanoid_bones"], bones);
    let value = yard.row("Left Toes").value;
    assert!(value.starts_with("ball_leaf_l  ·  "), "{value}");
}
