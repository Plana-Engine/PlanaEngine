use plana_asset::format::TextureSlot;
use plana_cooker::face_shade::FaceShadeLandmarks;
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
    assert_eq!(all.look_fields, json_object! {"ShadingModel": "Toon"});
    let face = &kit.materials[1];
    assert_eq!(face.pattern, "Kit_Face_SKIN");
    assert_eq!(face.texture_files.len(), 1);
    assert_eq!(face.texture_files[&TextureSlot::FaceSdf], "face_sdf.png");
    let face_look = json_object! {"FaceFeatureMap": true, "Role": "Face"};
    assert_eq!(face.look_fields, face_look);
    let tops = &kit.materials[6];
    assert_eq!(tops.pattern, "Kit_Tops_CLOTH");
    let control = &tops.texture_files[&TextureSlot::ToonControl];
    assert_eq!(control, "toon_control_cloth.png");
    assert_eq!(tops.look_fields.get("FabricSheen").as_bool(), Some(true));
}

#[test]
fn a_rule_can_name_one_material_and_a_pmx_summary_is_left_alone() {
    let pmx = parse(
        r#"{"Materials": [{"Name": "Body", "Ramp": "r.png", "MatCap": "m.png", "Outline": false}],
            "Mmd": {"Bones": 3}}"#,
    );
    assert!(!pmx.outline_normals);
    let [body] = &pmx.materials[..] else {
        panic!("{} rules", pmx.materials.len());
    };
    assert_eq!(body.name.as_deref(), Some("Body"));
    assert_eq!(body.texture_files[&TextureSlot::Ramp], "r.png");
    assert_eq!(body.texture_files[&TextureSlot::MatCap], "m.png");
    assert_eq!(body.look_fields, json_object! {"Outline": false});

    let detail = parse(
        r#"{"Materials": [{"Match": "Tile", "DetailNormal": "tile_detail.png", "DetailUvScale": 4}]}"#,
    );
    let tile = &detail.materials[0];
    assert_eq!(
        tile.texture_files[&TextureSlot::DetailNormal],
        "tile_detail.png"
    );
    assert_eq!(tile.look_fields, json_object! {"DetailUvScale": 4});

    assert_eq!(parse("{}").materials.len(), 0);
    let bones = parse(r#"{"HumanoidBones": {"leftHand": "Paw_L", "jaw": ""}}"#);
    assert_eq!(bones.humanoid_bones.len(), 2);
}

#[test]
fn a_rule_can_name_the_heights_of_a_face_to_draw_the_shade_for() {
    let sidecar = parse_cook_sidecar(
        br#"{"Materials": [{"Match": "Face", "FaceShade": {"EyeHeightM": 1.4, "ChinHeightM": 1.3}}]}"#,
    );
    let expected = FaceShadeLandmarks {
        eye_height_m: 1.4,
        chin_height_m: 1.3,
        ..FaceShadeLandmarks::default()
    };
    assert_eq!(sidecar.unwrap().materials[0].face_shade, Some(expected));
}

#[test]
fn a_malformed_sidecar_names_the_bad_key() {
    for (text, expected) in [
        ("{", "not valid JSON"),
        ("[]", "must be an object"),
        (r#"{"OutlineNormals": 1}"#, "OutlineNormals"),
        (r#"{"Materials": {}}"#, "Materials"),
        (r#"{"Materials": [3]}"#, "Materials[0]"),
        (r#"{"Materials": [{"Name": 3}]}"#, "Name"),
        (
            r#"{"Materials": [{"Name": "A", "Match": "B"}]}"#,
            "together with name",
        ),
        (r#"{"Materials": [{"Ramp": ["a.png"]}]}"#, "Ramp"),
        (r#"{"Materials": [{"Colour": "red"}]}"#, "Colour"),
        (
            r#"{"Materials": [{}, {"Role": "Tail"}]}"#,
            "Materials[1].Role",
        ),
        (
            r#"{"Materials": [{"CustomParams": [1, 2, 3, 4, 5]}]}"#,
            "CustomParams",
        ),
        (
            r#"{"Materials": [{"FaceSdf": "a.png", "FaceShade": {}}]}"#,
            "FaceShade",
        ),
        (
            r#"{"Materials": [{"ToonControl": "a.png", "HairShadeLocks": 9}]}"#,
            "HairShadeLocks",
        ),
        (r#"{"Textures": []}"#, "Textures"),
        (
            r#"{"HumanoidBones": {"tail": "Tail"}}"#,
            "HumanoidBones.tail",
        ),
        (
            r#"{"HumanoidBones": {"leftHand": "Paw", "rightHand": "Paw"}}"#,
            "another bone",
        ),
        (r#"{"HumanoidBones": {"leftHand": 3}}"#, "leftHand"),
    ] {
        let error = assert_fails(parse_cook_sidecar(text.as_bytes()), expected);
        assert_eq!(error.code, ErrorCode::InvalidData);
    }
}
