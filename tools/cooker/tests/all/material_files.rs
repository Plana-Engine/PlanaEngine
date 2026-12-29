use std::path::Path;
use std::process::Command;

use plana_asset::format::{AlphaMode, ShadingModel, TextureSlot};
use plana_asset::material::Material;
use plana_asset::source_files::{MATERIAL_SUFFIX, has_suffix};
use plana_cooker::app;
use plana_cooker::material::{MaterialCookSummary, cook_material_file};
use plana_core::NamedEnum;
use plana_core::error::Result;
use plana_core::json::Json;

use crate::{ContentFolder, assert_fails};

fn cook(folder: &ContentFolder, name: &str, text: &str, key: &str) -> Result<MaterialCookSummary> {
    let file = folder.write(name, text);
    cook_material_file(&file, &folder.cooked(), Some(key), false)
}

#[test]
fn only_a_named_material_json_is_a_material_file() {
    assert!(has_suffix("neon_block.material.json", MATERIAL_SUFFIX));
    assert!(has_suffix("NEON.MATERIAL.JSON", MATERIAL_SUFFIX));
    assert!(!has_suffix(".material.json", MATERIAL_SUFFIX));
    assert!(!has_suffix("neon.json", MATERIAL_SUFFIX));
}

#[test]
fn a_material_has_what_its_file_says_and_the_rest_from_its_parent() {
    let folder = ContentFolder::new();
    folder.write(
        "engine/content/materials/neon_base.material.json",
        r#"{
            "schema_version": 1, "base_color": [0.2, 0.2, 0.2, 1.0], "emissive_nits": [0.1, 0.1, 0.1],
            "metallic": 0.15, "roughness": 0.35, "alpha_mode": "Opaque", "double_sided": true,
            "shading_model": "LitPbr", "albedo_texture": "game://textures/crystal",
            "custom_shader": "game://shaders/NeonBlock.slang"
        }"#,
    );
    let cook_cyan = || {
        let name = "engine/content/materials/neon_cyan.material.json";
        let text = r#"{
            "parent": "game://materials/neon_base.material.json",
            "base_color": [0.0, 0.9, 1.0, 0.85], "emissive_nits": [0.0, 1.8, 2.4], "alpha_mode": "Blend"
        }"#;
        cook(&folder, name, text, "engine://materials/neon_cyan").unwrap()
    };
    let summary = cook_cyan();
    assert_eq!(summary.key, "engine://materials/neon_cyan");
    assert_eq!(
        summary.custom_shader.as_deref(),
        Some("game://shaders/NeonBlock.slang")
    );
    assert!(!summary.file.skipped_up_to_date);
    assert!(cook_cyan().file.skipped_up_to_date);

    let cyan = folder.load::<Material>("engine://materials/neon_cyan");
    assert_eq!(cyan.record.base_color, [0.0, 0.9, 1.0, 0.85]);
    assert_eq!(cyan.record.emissive_nits, [0.0, 1.8, 2.4]);
    assert_eq!(cyan.record.alpha_mode, AlphaMode::Blend);
    assert_eq!(cyan.record.metallic, 0.15);
    assert_eq!(cyan.record.roughness, 0.35);
    assert_eq!(cyan.record.double_sided, 1);
    assert_eq!(cyan.record.shading_model, ShadingModel::LitPbr);
    assert_eq!(
        cyan.textures[TextureSlot::Albedo].as_deref(),
        Some("game://textures/crystal")
    );
    assert_eq!(
        cyan.custom_shader.as_deref(),
        Some("game://shaders/NeonBlock.slang")
    );

    // A game's own file of the same name is not the engine's.
    folder.write(
        "samples/sample/content/materials/neon_base.material.json",
        r#"{"custom_shader": "game://shaders/Other.slang"}"#,
    );
    let of_game = cook(
        &folder,
        "samples/sample/content/materials/neon_game.material.json",
        r#"{"parent": "engine://materials/neon_base.material.json"}"#,
        "game://materials/neon_game",
    );
    assert_eq!(
        of_game.unwrap().custom_shader.as_deref(),
        Some("game://shaders/NeonBlock.slang")
    );
}

#[test]
fn a_game_outside_the_engine_takes_a_parent_from_the_engine_of_the_cooker() {
    let folder = ContentFolder::new();
    let cooker = Path::new(env!("CARGO_BIN_EXE_plana_cooker"));
    let installed = folder.path("installed").join(cooker.file_name().unwrap());
    folder.write(
        "installed/content/materials/base.material.json",
        r#"{"roughness": 0.25}"#,
    );
    std::fs::copy(cooker, &installed).unwrap();
    folder.write("game/plana_project.json", "{}");
    folder.write(
        "game/content/materials/child.material.json",
        r#"{"parent": "engine://materials/base.material.json"}"#,
    );
    let cooked = Command::new(installed)
        .arg("--content")
        .arg(folder.path("game/content"))
        .arg("--output")
        .arg(folder.cooked())
        .output()
        .unwrap();
    assert!(cooked.status.success(), "{cooked:?}");
    let child = folder.load::<Material>("game://materials/child.material.json");
    assert_eq!(child.record.roughness, 0.25);
}

#[test]
fn every_texture_slot_of_a_material_file_reaches_the_material() {
    let folder = ContentFolder::new();
    let path_of = |slot: &str| format!("game://textures/{slot}.png");
    let mut file = Json::object();
    for (name, _) in TextureSlot::ALL {
        file.set(&format!("{name}_texture"), path_of(name));
    }
    let key = "engine://materials/all_slots";
    cook(
        &folder,
        "all_slots.material.json",
        &file.to_compact_text(),
        key,
    )
    .unwrap();
    let material = folder.load::<Material>(key);
    for &(name, slot) in TextureSlot::ALL {
        assert_eq!(material.textures[slot], Some(path_of(name)));
    }
}

#[test]
fn a_bad_material_file_says_what_is_wrong() {
    let folder = ContentFolder::new();
    folder.write("b.material.json", r#"{"parent": "bad.material.json"}"#);
    for (text, expected) in [
        (r#"{"not_a_real_field": 123}"#, "unknown key"),
        (r#"{"custom_shader": "game://shaders/Neon.glsl"}"#, ".slang"),
        // No shader lookup would find an extension in capitals.
        (
            r#"{"custom_shader": "game://shaders/Neon.SLANG"}"#,
            ".slang",
        ),
        (r#"{"parent": "b.material.json"}"#, "Circular"),
        ("{not valid json", "Invalid JSON"),
        ("[1, 2, 3]", "JSON object"),
        (r#"{"schema_version": 99}"#, "schema_version"),
        (r#"{"base_color": [1.0, 2.0]}"#, "3 to 4"),
        (r#"{"alpha_mode": "Translucent"}"#, "Opaque, Mask or Blend"),
        (r#"{"albedo_texture": "textures/no_root"}"#, "engine://"),
        (r#"{"custom_shader": "shaders/Neon.slang"}"#, "engine://"),
        (r#"{"custom_shader": "game://shaders/../Neon.slang"}"#, ".."),
        (r#"{"parent": 42}"#, "'parent'"),
        (r#"{"parent": ""}"#, "empty"),
        (r#"{"parent": "a\\b.material.json"}"#, "forward slashes"),
        (r#"{"parent": "game://../evil"}"#, ".."),
        (r#"{"parent": "game://materials/base"}"#, "content/"),
        (
            r#"{"parent": "does_not_exist.material.json"}"#,
            "Cannot open",
        ),
    ] {
        assert_fails(
            cook(&folder, "bad.material.json", text, "engine://bad"),
            expected,
        );
    }
    let missing = folder.path("missing.material.json");
    assert!(cook_material_file(&missing, &folder.cooked(), None, false).is_err());

    let mask = r#"{"alpha_mode": "Mask", "albedo_texture": "", "custom_shader": ""}"#;
    let name = "mask.material.json";
    assert_fails(
        cook(&folder, name, mask, "materials/no_root"),
        "content root",
    );
    cook(&folder, name, mask, "engine://mask").unwrap();
}

#[test]
fn the_command_line_cooks_material_files() {
    let folder = ContentFolder::new();
    let good = folder.write("good.material.json", r#"{"roughness": 0.5}"#);
    let broken = folder.write("broken.material.json", r#"{"unknown_cli_key": 1}"#);
    let cooked = folder.cooked();
    let run = |input: &std::path::Path, more: &[&str]| {
        let mut args = vec!["--input", input.to_str().unwrap()];
        args.extend(["--output", cooked.to_str().unwrap()]);
        args.extend(more);
        app::run(&args.into_iter().map(str::to_owned).collect::<Vec<_>>())
    };
    let prefix = ["--prefix", "game://materials/good"];
    assert_eq!(run(&good, &prefix), 0);
    assert_eq!(run(&good, &prefix), 0);
    assert_eq!(run(&good, &["--json"]), 0);
    assert_eq!(run(&broken, &[]), 1);
}

#[test]
fn a_game_in_any_folder_called_games_takes_a_parent_from_the_engine_of_the_cooker() {
    let folder = ContentFolder::new();
    let cooker = Path::new(env!("CARGO_BIN_EXE_plana_cooker"));
    let installed = folder.path("installed").join(cooker.file_name().unwrap());
    folder.write(
        "installed/content/materials/base.material.json",
        r#"{"roughness": 0.25}"#,
    );
    std::fs::copy(cooker, &installed).unwrap();
    // The person's own folder for games, nowhere near the engine.
    folder.write("games/star/plana_project.json", "{}");
    folder.write(
        "games/star/content/materials/child.material.json",
        r#"{"parent": "engine://materials/base.material.json"}"#,
    );
    let cooked = Command::new(installed)
        .arg("--content")
        .arg(folder.path("games/star/content"))
        .arg("--output")
        .arg(folder.cooked())
        .output()
        .unwrap();
    assert!(cooked.status.success(), "{cooked:?}");
    let child = folder.load::<Material>("game://materials/child.material.json");
    assert_eq!(child.record.roughness, 0.25);
}
