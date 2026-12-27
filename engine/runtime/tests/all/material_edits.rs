//! Looks of materials that are changed live over the cooked ones.

use plana_asset::format::PartRole;
use plana_asset::lease::Lease;
use plana_asset::material::Material;
use plana_core::error::ErrorCode;
use plana_core::json::Json;
use plana_core::json_object;

use crate::arena::{ArenaGame, Play};

const CLOTH: &str = "engine://models/kit.gltf/mat_5";
const HAIR: &str = "engine://models/kit.gltf/mat_2";

struct Kit {
    play: Play,
    _materials: [Lease<Material>; 2],
}

fn material(roughness: f32) -> Material {
    let mut material = Material::default();
    material.record.roughness = roughness;
    material
}
fn start() -> Kit {
    let play = Play::new();
    let materials = [CLOTH, HAIR].map(|path| play.assets().add_made(path, material(0.75)));
    Kit {
        play,
        _materials: materials,
    }
}

impl Play {
    fn field(&self, path: &str, field: &str) -> Json {
        self.material_look(path).unwrap().get(field).clone()
    }
    fn change(&mut self, path: &str, fields: Json) {
        self.change_material_look(path, &fields).unwrap();
    }
}

#[test]
fn a_changed_look_is_drawn_until_it_is_reset() {
    let Kit { mut play, .. } = start();
    let cooked = play.material_look(CLOTH).unwrap();
    play.change(
        CLOTH,
        json_object! { "Role": "Hair", "OutlineWidthScale": 0.5 },
    );
    let drawn = play.material_overrides().clone();
    assert_eq!(drawn[CLOTH].record.part_role, PartRole::Hair);
    play.change(CLOTH, json_object! { "Outline": false });
    assert_eq!(play.field(CLOTH, "Role"), Json::from("Hair"));
    assert_eq!(play.field(CLOTH, "Outline"), Json::from(false));

    assert!(play.reset_material_look(CLOTH));
    assert!(!play.reset_material_look(CLOTH));
    assert_eq!(play.reset_material_looks(), 0);
    assert_eq!(play.material_look(CLOTH).unwrap(), cooked);
    assert!(play.material_overrides().is_empty());
    assert!(drawn.contains_key(CLOTH));
}

#[test]
fn a_wrong_field_value_or_material_is_refused() {
    let Kit { mut play, .. } = start();
    play.change(CLOTH, json_object! { "Role": "Hair" });
    let one_number = Json::from(vec![Json::from(1)]);
    for wrong in [
        json_object! { "BaseColor": one_number },
        json_object! { "Role": "Tail" },
    ] {
        let refused = play.change_material_look(CLOTH, &wrong).unwrap_err();
        assert_eq!(refused.code, ErrorCode::InvalidData);
    }
    assert_eq!(play.field(CLOTH, "Role"), Json::from("Hair"));
    let unknown = "engine://models/kit.gltf/no_such_mat";
    let change = json_object! { "Role": "Hair" };
    let refused = play.change_material_look(unknown, &change).unwrap_err();
    assert_eq!(refused.code, ErrorCode::NotFound);
    assert!(refused.message.contains("no_such_mat"));
}

#[test]
fn a_look_changed_back_to_the_cooked_one_is_no_change() {
    let Kit { mut play, .. } = start();
    let role = play.field(CLOTH, "Role");
    play.change(CLOTH, json_object! { "Role": "Hair" });
    play.change(CLOTH, json_object! { "Role": role });
    assert!(play.changed_material_looks().is_empty());
}

#[test]
fn a_saved_look_is_no_unsaved_change_until_it_is_changed_back() {
    let Kit { mut play, .. } = start();
    let before = play.field(CLOTH, "Roughness");
    play.change(CLOTH, json_object! { "Roughness": 0.25 });
    let look = play.material_look(CLOTH).unwrap();
    play.note_saved_material_look(CLOTH, look);
    assert!(play.unsaved_material_looks().is_empty());
    assert!(play.changed_material_looks().contains_key(CLOTH));
    // The file holds the other look, and what is cooked is older than it.
    play.change(CLOTH, json_object! { "Roughness": before });
    assert!(play.unsaved_material_looks().contains_key(CLOTH));
}

#[test]
fn a_saved_look_goes_once_it_is_cooked() {
    let Kit { mut play, .. } = start();
    for path in [CLOTH, HAIR] {
        play.change(path, json_object! { "Roughness": 0.25 });
        let look = play.material_look(path).unwrap();
        play.note_saved_material_look(path, look);
    }
    // Changed again since the save.
    play.change(HAIR, json_object! { "Role": "Hair" });
    let _cooked = [CLOTH, HAIR].map(|path| play.assets().add_made(path, material(0.25)));
    play.reload_all_files();
    play.frames(1);
    assert_eq!(play.saved_material_look(CLOTH), None);
    let changed: Vec<_> = play.changed_material_looks().into_keys().collect();
    assert_eq!(changed, [HAIR]);
}

#[test]
fn changed_looks_outlive_a_fast_restart_and_a_game_swap() {
    let Kit { mut play, .. } = start();
    play.change(CLOTH, json_object! { "Role": "Hair" });
    let file = play.disk.folder.path().join("fast_restart.json");
    let file = file.to_str().unwrap();
    play.write_fast_restart(file).unwrap();
    play.reset_material_looks();
    play.change(HAIR, json_object! { "Outline": false });
    assert_eq!(play.load_fast_restart(file).unwrap(), [""; 0]);
    let changed: Vec<_> = play.changed_material_looks().into_keys().collect();
    assert_eq!(changed, [CLOTH]);
    play.swap_game(Some(Box::new(ArenaGame))).unwrap();
    assert_eq!(play.field(CLOTH, "Role"), Json::from("Hair"));
}
