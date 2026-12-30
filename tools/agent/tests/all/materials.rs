//! Material looks changed live and saved, on a model that is cooked for the test.

use std::path::{Path, PathBuf};
use std::time::Instant;

use plana_agent::unsaved::WRITE_INTERVAL;
use plana_asset::material::Material;
use plana_cooker::gltf_cook::{GltfCookOptions, cook_gltf_file};
use plana_core::error::ErrorCode;
use plana_core::json::Json;
use plana_core::json_object;

use crate::engine::TestEngine;

const KIT: &str = "engine://models/toon_test_kit/toon_test_kit.gltf";
const CLOTH: &str = "engine://models/toon_test_kit/toon_test_kit.gltf/mat_5";
const HAIR: &str = "engine://models/toon_test_kit/toon_test_kit.gltf/mat_2";
const PAINT: &str = "engine://models/toon_test_kit/paint.material.json";

fn copy_kit(to: &Path) {
    let from =
        Path::new(env!("CARGO_MANIFEST_DIR")).join("../../engine/content/models/toon_test_kit");
    std::fs::create_dir_all(to).unwrap();
    for file in std::fs::read_dir(from).unwrap() {
        let file = file.unwrap();
        std::fs::copy(file.path(), to.join(file.file_name())).unwrap();
    }
}

struct Kit {
    engine: TestEngine,
}

impl Kit {
    fn new() -> Self {
        let engine = TestEngine::with(|config| {
            let content = config.files.content_root.as_ref().unwrap();
            let folder = content.join("models/toon_test_kit");
            copy_kit(&folder);
            let options = GltfCookOptions {
                key: Some(KIT.to_owned()),
                ..GltfCookOptions::default()
            };
            let gltf = folder.join("toon_test_kit.gltf");
            cook_gltf_file(&gltf, &content.join("cooked"), &options).unwrap();
        });
        Self { engine }
    }

    fn file(&self, name: &str) -> PathBuf {
        self.engine
            .folder
            .path()
            .join("content/models/toon_test_kit")
            .join(name)
    }
    fn read(&self, name: &str) -> Json {
        Json::parse(&std::fs::read(self.file(name)).unwrap()).unwrap()
    }
    fn write(&self, name: &str, text: &str) {
        std::fs::write(self.file(name), text).unwrap();
    }

    #[track_caller]
    fn run(&mut self, command: &str, params: Json) -> Json {
        self.engine.call(command, params).unwrap()
    }
    #[track_caller]
    fn patch(&mut self, path: &str, patch: Json) -> Json {
        self.run(
            "material_patch",
            json_object! { "path": path, "patch": patch },
        )
    }
    fn refusal(&mut self, path: &str, patch: Json) -> plana_core::error::Error {
        let params = json_object! { "path": path, "patch": patch };
        self.engine.call("material_patch", params).unwrap_err()
    }
    fn save(&mut self, path: &str) -> Json {
        self.run("material_save", json_object! { "path": path })
    }
    fn look(&self, path: &str) -> Json {
        self.engine.commands.runtime().material_look(path).unwrap()
    }
    fn is_changed(&self, path: &str) -> bool {
        self.engine
            .commands
            .runtime()
            .material_overrides()
            .contains_key(path)
    }
}

#[test]
fn a_material_is_inspected_and_changed_live() {
    let mut kit = Kit::new();
    let listed = kit.run("material_inspect", json_object! { "path": KIT });
    let materials = listed["materials"].elements();
    assert!(materials.len() >= 7);
    let cloth = materials
        .iter()
        .find(|entry| entry.str_or("path", "") == CLOTH)
        .unwrap();
    assert_eq!(cloth["source_name"].as_str(), Some("Kit_Tops_CLOTH"));
    assert_eq!(cloth["overridden"].as_bool(), Some(false));
    assert_eq!(cloth["values"]["role"].as_str(), Some("Cloth"));
    assert_eq!(cloth["values"]["shading_model"].as_str(), Some("Toon"));

    let patched = kit.patch(
        CLOTH,
        json_object! { "role": "Hair", "outline_width_scale": 0.5 },
    );
    assert_eq!(patched["values"]["role"].as_str(), Some("Hair"));
    let rule =
        json_object! { "name": "Kit_Tops_CLOTH", "role": "Hair", "outline_width_scale": 0.5 };
    assert_eq!(patched["cook_json_rule"], rule);
    kit.patch(CLOTH, json_object! { "outline": false });

    let one = kit.run("material_inspect", json_object! { "path": CLOTH });
    let [entry] = one["materials"].elements() else {
        panic!("one material was asked for")
    };
    assert_eq!(entry["overridden"].as_bool(), Some(true));
    assert_eq!(entry["values"]["role"].as_str(), Some("Hair"));
    assert_eq!(entry["values"]["outline"].as_bool(), Some(false));
    assert_eq!(entry["cooked"]["role"].as_str(), Some("Cloth"));
}

#[test]
fn a_wrong_field_value_or_material_changes_nothing() {
    let mut kit = Kit::new();
    let before = kit.look(CLOTH);
    let one_number = Json::from(vec![1.0]);
    for wrong in [
        json_object! { "base_color": one_number },
        json_object! { "role": "Tail" },
        json_object! { "toon_params": 1 },
        json_object! { "role": Json::Null },
        Json::object(),
    ] {
        assert_eq!(kit.refusal(CLOTH, wrong).code, ErrorCode::InvalidData);
    }
    let no_such = format!("{KIT}/no_such_mat");
    let missing = kit.refusal(&no_such, json_object! { "role": "Hair" });
    assert_eq!(missing.code, ErrorCode::NotFound);
    assert!(missing.message.contains("no_such_mat"));
    let inspected = kit
        .engine
        .call("material_inspect", json_object! { "path": no_such });
    assert_eq!(inspected.unwrap_err().code, ErrorCode::NotFound);
    assert_eq!(kit.look(CLOTH), before);
}

#[test]
fn taking_back_an_older_step_keeps_the_newer_looks() {
    let mut kit = Kit::new();
    let before = kit.look(CLOTH);
    kit.patch(CLOTH, json_object! { "role": "Hair" });
    kit.patch(CLOTH, json_object! { "outline": false });
    kit.patch(HAIR, json_object! { "outline": false });
    kit.run("edit_revert", json_object! { "step": 0 });
    assert_eq!(&kit.look(CLOTH)["role"], &before["role"]);
    assert_eq!(kit.look(CLOTH)["outline"].as_bool(), Some(false));
    assert_eq!(kit.look(HAIR)["outline"].as_bool(), Some(false));
    kit.run("edit_revert", json_object! { "step": 1 });
    assert_eq!(kit.look(CLOTH), before);
    assert!(!kit.is_changed(CLOTH));
}

#[test]
fn a_reset_is_an_undo_step_only_when_it_took_a_change_off() {
    let mut kit = Kit::new();
    let cloth = json_object! { "path": CLOTH };
    let reset = kit.run("material_reset", cloth.clone());
    assert_eq!(reset["reset"].as_u64(), Some(0));
    assert!(kit.engine.commands.undo_stack().steps().is_empty());

    kit.patch(CLOTH, json_object! { "role": "Hair" });
    kit.patch(HAIR, json_object! { "outline": false });
    let reset = kit.run("material_reset", cloth);
    assert_eq!(reset["reset"].as_u64(), Some(1));
    assert!(kit.is_changed(HAIR));
    let undone = kit.run("edit_undo", Json::object());
    assert_eq!(undone["summary"].as_str(), Some("material looks restored"));
    assert_eq!(kit.look(CLOTH)["role"].as_str(), Some("Hair"));
    let reset = kit.run("material_reset", Json::object());
    assert_eq!(reset["reset"].as_u64(), Some(2));
}

#[test]
fn a_patch_with_the_values_that_are_there_is_no_step_and_no_change() {
    let mut kit = Kit::new();
    let outline = kit.look(CLOTH)["outline"].clone();
    kit.patch(CLOTH, json_object! { "outline": outline });
    assert!(kit.engine.commands.undo_stack().steps().is_empty());
    assert!(!kit.is_changed(CLOTH));
}

#[test]
fn a_save_changes_only_the_rule_of_the_material() {
    let mut kit = Kit::new();
    let sidecar = "toon_test_kit.gltf.cook.json";
    let refused = kit
        .engine
        .call("material_save", json_object! { "path": CLOTH });
    assert_eq!(refused.unwrap_err().code, ErrorCode::NotFound);

    // "Match" finds its text anywhere in a name, so this rule covers more materials than the saved one.
    let shared = json_object! { "match": "Kit_Tops_CLOTH", "role": "Cloth", "roughness": 0.75 };
    let before = json_object! { "outline_normals": true, "materials": vec![shared.clone()] };
    kit.write(sidecar, &before.to_canonical_text());
    for roughness in [0.25, 0.5] {
        kit.patch(CLOTH, json_object! { "roughness": roughness });
        let saved = kit.save(CLOTH);
        assert_eq!(
            saved["file"].as_str(),
            Some(format!("{KIT}.cook.json").as_str())
        );
        assert_eq!(saved["saved"], json_object! { "roughness": roughness });
        let own = json_object! { "name": "Kit_Tops_CLOTH", "roughness": roughness };
        let after = kit.read(sidecar);
        assert_eq!(after["materials"].elements(), [shared.clone(), own]);
        assert_eq!(after["outline_normals"].as_bool(), Some(true));
    }
    assert!(kit.is_changed(CLOTH));
}

#[test]
fn a_material_file_takes_the_changed_keys_and_keeps_what_changed_in_it() {
    let mut kit = Kit::new();
    kit.write("paint.material.json", r#"{"metallic": 0.5}"#);
    let assets = kit.engine.commands.runtime().assets();
    let _loaded = assets.add_made(PAINT, Material::default());
    let cooked = kit.look(PAINT);

    kit.patch(PAINT, json_object! { "role": "Hair", "roughness": 0.25 });
    assert_eq!(kit.save(PAINT)["file"].as_str(), Some(PAINT));
    let saved = json_object! { "metallic": 0.5, "role": "Hair", "roughness": 0.25 };
    assert_eq!(kit.read("paint.material.json"), saved);

    kit.write(
        "paint.material.json",
        r#"{"metallic": 1.0, "role": "Hair", "roughness": 0.75}"#,
    );
    kit.patch(PAINT, json_object! { "role": "Cloth" });
    kit.save(PAINT);
    let saved = json_object! { "metallic": 1.0, "role": "Cloth", "roughness": 0.75 };
    assert_eq!(kit.read("paint.material.json"), saved);

    // The cooked look is older than the file, so going back to it is a change to save.
    kit.patch(PAINT, json_object! { "role": cooked["role"].clone() });
    kit.save(PAINT);
    assert_eq!(&kit.read("paint.material.json")["role"], &cooked["role"]);
}

#[test]
fn unsaved_looks_come_back_after_a_crash() {
    let folder = tempfile::tempdir().unwrap();
    let file = folder.path().join("unsaved_edits.json");
    let mut crashed = Kit::new();
    crashed.engine.commands.kept_edits_mut().open(file.clone());
    crashed.patch(CLOTH, json_object! { "role": "Hair" });
    let now = Instant::now() + WRITE_INTERVAL;
    crashed.engine.commands.keep_unsaved_edits(now);
    drop(crashed);

    let mut next = Kit::new();
    next.engine.commands.kept_edits_mut().open(file);
    assert!(!next.is_changed(CLOTH));
    next.run("scene_recover", Json::object());
    assert!(next.is_changed(CLOTH) && !next.is_changed(HAIR));
    assert_eq!(next.look(CLOTH)["role"].as_str(), Some("Hair"));
}

#[test]
fn unsaved_looks_outlive_a_fast_restart() {
    let folder = tempfile::tempdir().unwrap();
    let file = folder.path().join("fast_restart.json");
    let file = file.to_str().unwrap();
    let mut kit = Kit::new();
    kit.patch(CLOTH, json_object! { "role": "Hair" });
    let runtime = kit.engine.commands.runtime_mut();
    runtime.write_fast_restart(file).unwrap();

    let mut next = Kit::new();
    let runtime = next.engine.commands.runtime_mut();
    runtime.load_fast_restart(file).unwrap();
    assert!(next.is_changed(CLOTH) && !next.is_changed(HAIR));
    assert_eq!(next.look(CLOTH)["role"].as_str(), Some("Hair"));
}
