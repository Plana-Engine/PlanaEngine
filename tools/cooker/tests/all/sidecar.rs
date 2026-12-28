use plana_asset::format::TextureSlot;
use plana_cooker::sidecar::{CookSidecar, parse_cook_sidecar};
use plana_core::error::ErrorCode;
use plana_core::json_object;

use crate::{assert_fails, content};

fn parse(text: &str) -> CookSidecar {
    parse_cook_sidecar(text.as_bytes()).unwrap()
}

#[test]
fn a_sidecar_gives_material_rules_in_their_order() {
    let file = content().join("models/toon_test_kit/toon_test_kit.gltf.cook.json");
    let kit = parse_cook_sidecar(&std::fs::read(file).unwrap()).unwrap();
    assert!(kit.outline_normals);
    let all = &kit.materials[0];
    assert_eq!((all.pattern.as_str(), &all.name), ("*", &None));
    assert_eq!(all.look_fields, json_object! {"shading_model": "Toon"});
    let face = &kit.materials[1];
    assert_eq!(face.pattern, "Kit_Face_SKIN");
    assert_eq!(face.texture_files.len(), 1);
    assert_eq!(face.texture_files[&TextureSlot::FaceSdf], "face_sdf.png");
    let face_look = json_object! {"face_feature_map": true, "role": "Face"};
    assert_eq!(face.look_fields, face_look);
    let tops = &kit.materials[6];
    assert_eq!(tops.pattern, "Kit_Tops_CLOTH");
    let control = &tops.texture_files[&TextureSlot::ToonControl];
    assert_eq!(control, "toon_control_cloth.png");
    assert_eq!(tops.look_fields["fabric_sheen"].as_bool(), Some(true));
}

#[test]
fn a_rule_can_name_one_material_and_a_pmx_summary_is_left_alone() {
    let pmx = parse(
        r#"{"materials": [{"name": "Body", "ramp": "r.png", "mat_cap": "m.png", "outline": false}],
            "mmd": {"bones": 3}}"#,
    );
    assert!(!pmx.outline_normals);
    let [body] = &pmx.materials[..] else {
        panic!("{} rules", pmx.materials.len());
    };
    assert_eq!(body.name.as_deref(), Some("Body"));
    assert_eq!(body.texture_files[&TextureSlot::Ramp], "r.png");
    assert_eq!(body.texture_files[&TextureSlot::MatCap], "m.png");
    assert_eq!(body.look_fields, json_object! {"outline": false});

    let detail = parse(
        r#"{"materials": [{"match": "Tile", "detail_normal": "tile_detail.png", "detail_uv_scale": 4}]}"#,
    );
    let tile = &detail.materials[0];
    assert_eq!(
        tile.texture_files[&TextureSlot::DetailNormal],
        "tile_detail.png"
    );
    assert_eq!(tile.look_fields, json_object! {"detail_uv_scale": 4});

    assert_eq!(parse("{}").materials.len(), 0);
    let bones = parse(r#"{"humanoid_bones": {"leftHand": "Paw_L", "jaw": ""}}"#);
    assert_eq!(bones.humanoid_bones.len(), 2);
}

#[test]
fn a_malformed_sidecar_names_the_bad_key() {
    for (text, expected) in [
        ("{", "not valid JSON"),
        ("[]", "must be an object"),
        (r#"{"outline_normals": 1}"#, "outline_normals"),
        (r#"{"materials": {}}"#, "materials"),
        (r#"{"materials": [3]}"#, "materials[0]"),
        (r#"{"materials": [{"name": 3}]}"#, "name"),
        (
            r#"{"materials": [{"name": "A", "match": "B"}]}"#,
            "together with name",
        ),
        (r#"{"materials": [{"ramp": ["a.png"]}]}"#, "ramp"),
        (r#"{"materials": [{"colour": "red"}]}"#, "colour"),
        (
            r#"{"materials": [{}, {"role": "Tail"}]}"#,
            "materials[1].role",
        ),
        (
            r#"{"materials": [{"custom_params": [1, 2, 3, 4, 5]}]}"#,
            "custom_params",
        ),
        (
            r#"{"materials": [{"face_shade": {"eye_height_m": 1.4}}]}"#,
            "face_shade",
        ),
        (
            r#"{"materials": [{"hair_shade_locks": 9}]}"#,
            "hair_shade_locks",
        ),
        (r#"{"textures": []}"#, "textures"),
        (
            r#"{"humanoid_bones": {"tail": "Tail"}}"#,
            "humanoid_bones.tail",
        ),
        (
            r#"{"humanoid_bones": {"leftHand": "Paw", "rightHand": "Paw"}}"#,
            "another bone",
        ),
        (r#"{"humanoid_bones": {"leftHand": 3}}"#, "leftHand"),
    ] {
        let error = assert_fails(parse_cook_sidecar(text.as_bytes()), expected);
        assert_eq!(error.code, ErrorCode::InvalidData);
    }
}
