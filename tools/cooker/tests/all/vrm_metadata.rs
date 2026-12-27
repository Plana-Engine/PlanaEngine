use plana_asset::format::AlphaMode;
use plana_asset::humanoid::{BoneId, ExpressionPreset};
use plana_cooker::vrm::{
    MorphOwner, VrmMetadata, VrmVersion, extract_raw_gltf_json, extract_vrm_metadata,
};
use plana_core::error::{ErrorCode, Result};
use plana_core::json::Json;
use plana_core::math::Vec3;

use crate::{ContentFolder, assert_fails, assert_near};

fn extract(gltf: &str) -> Result<VrmMetadata> {
    extract_vrm_metadata(&Json::parse(gltf.as_bytes()).unwrap())
}

#[test]
fn vrm_1_has_morph_names_mtoon_hints_bones_and_expressions() {
    let meta = extract(
        r#"{
        "asset": {"version": "2.0"},
        "meshes": [
            {"primitives": [{"targets": [{}, {}, {}], "extras": {"targetNames": ["Blink", "Joy"]}}],
             "weights": [0.25, 0.5]},
            {"primitives": [{"attributes": {}}]}
        ],
        "materials": [
            {"name": "Skin", "extensions": {"VRMC_materials_mtoon": {
                "shadingShiftFactor": -0.1, "shadeColorFactor": [0.5, 0.25, 1.0],
                "shadeMultiplyTexture": {"index": 3}}}},
            {"name": "Plain"}
        ],
        "extensions": {"VRMC_vrm": {
            "specVersion": "1.0",
            "humanoid": {"humanBones": {"hips": {"node": 4}, "notABone": {"node": 9}}},
            "expressions": {
                "preset": {
                    "happy": {"isBinary": true, "morphTargetBinds": [
                        {"node": 1, "index": 1, "weight": 0.8}, {"node": -1, "index": 0}]},
                    "neutral": {},
                    "sad": {"morphTargetBinds": []}
                },
                "custom": {"Wink": {"morphTargetBinds": [{"node": 1, "index": 0}]}}
            }
        }}
    }"#,
    )
    .unwrap();
    assert_eq!(meta.version, Some(VrmVersion::V1));

    assert_eq!(meta.mesh_morph_names.len(), 2);
    assert_eq!(meta.mesh_morph_names[0], ["Blink", "Joy", "morph_2"]);
    assert_eq!(meta.mesh_morph_names[1], Vec::<String>::new());
    assert_eq!(meta.mesh_default_morph_weights[0], [0.25, 0.5, 0.0]);
    assert_eq!(meta.mesh_default_morph_weights[1], [] as [f32; 0]);

    assert_eq!(meta.material_hints.len(), 2);
    let skin = &meta.material_hints[0];
    assert!(skin.is_mtoon);
    assert_eq!(skin.shading_shift, -0.1);
    assert_eq!(skin.shade_color, Some(Vec3::new(0.5, 0.25, 1.0)));
    assert_eq!(skin.shade_multiply_texture, Some(3));
    assert!(!meta.material_hints[1].is_mtoon);

    assert_eq!(meta.bone_nodes[BoneId::Hips as usize], Some(4));

    assert_eq!(meta.expressions.len(), 3);
    let expression = |name: &str| {
        let mut all = meta.expressions.iter();
        all.find(|expression| expression.custom_name == name)
            .unwrap()
    };
    let happy = expression("happy");
    assert_eq!(happy.preset, Some(ExpressionPreset::Happy));
    assert!(happy.is_binary);
    assert_eq!(happy.morph_binds.len(), 1);
    assert_eq!(happy.morph_binds[0].owner, MorphOwner::Node(1));
    assert_eq!(happy.morph_binds[0].weight_scale, 0.8);
    let wink = expression("Wink");
    assert_eq!(wink.preset, None);
    assert_eq!(wink.morph_binds[0].weight_scale, 1.0);
}

#[test]
fn vrm_0_has_bones_blend_shape_groups_and_mtoon_properties() {
    let meta = extract(
        r#"{
        "materials": [{"name": "Hair"}, {"name": "Cloth"}, {"name": "Face"}],
        "extensions": {"VRM": {
            "humanoid": {"humanBones": [{"bone": "hips", "node": 2}, {"bone": "unknownBone", "node": 5}]},
            "blendShapeMaster": {"blendShapeGroups": [
                {"name": "Joy", "presetName": "joy", "binds": [{"mesh": 0, "index": 2, "weight": 50}]},
                {"name": "Fun", "presetName": "unknown", "isBinary": true, "binds": [{"mesh": 1, "index": 0}]},
                {"name": "Empty", "presetName": "sorrow", "binds": []}
            ]},
            "materialProperties": [
                {"shader": "VRM/MToon", "floatProperties": {"_ShadeShift": 0.2, "_BlendMode": 1, "_Cutoff": 0.3,
                 "_CullMode": 0}, "vectorProperties": {"_ShadeColor": [0.5, 0.5, 0.5, 1.0]},
                 "textureProperties": {"_ShadeTexture": 7}},
                {"shader": "VRM/MToon", "floatProperties": {"_BlendMode": 2, "_CullMode": 2}},
                {"shader": "Standard"},
                {"shader": "VRM/MToon"}
            ]
        }}
    }"#,
    )
    .unwrap();
    assert_eq!(meta.version, Some(VrmVersion::V0));
    assert_eq!(meta.bone_nodes[BoneId::Hips as usize], Some(2));

    assert_eq!(meta.expressions.len(), 2);
    assert_eq!(meta.expressions[0].custom_name, "Joy");
    assert_eq!(meta.expressions[0].morph_binds[0].weight_scale, 0.5);
    assert_eq!(meta.expressions[1].custom_name, "Fun");
    assert!(meta.expressions[1].is_binary);
    assert_eq!(meta.expressions[1].morph_binds[0].weight_scale, 1.0);

    let [hair, cloth, face] = &meta.material_hints[..] else {
        panic!("one hint per material");
    };
    assert!(hair.is_mtoon);
    // VRM 0.x shades from 0.2 and is fully lit from 0.28; as VRM 1.0 that is a shift of -0.24.
    assert_near(hair.shading_shift, -0.24, 1e-6);
    assert_eq!(hair.alpha_mode, Some(AlphaMode::Mask));
    assert_eq!(hair.alpha_cutoff, 0.3);
    assert_eq!(hair.double_sided, Some(true));
    assert_near(hair.shade_color.unwrap().x, 0.214_041, 1e-6);
    assert_eq!(hair.shade_multiply_texture, Some(7));
    assert_near(cloth.shading_shift, -0.05, 1e-6);
    assert_eq!(cloth.alpha_mode, Some(AlphaMode::Blend));
    assert_eq!(cloth.double_sided, Some(false));
    assert!(!face.is_mtoon);
}

#[test]
fn a_vrm_0_material_that_is_always_lit_stays_always_lit() {
    let meta = extract(
        r#"{
        "materials": [{"name": "Face"}],
        "extensions": {"VRM": {"materialProperties": [
            {"shader": "VRM/MToon", "floatProperties": {"_ShadeShift": -1.0, "_ShadeToony": 1.0}}
        ]}}
    }"#,
    )
    .unwrap();
    assert_eq!(meta.material_hints.len(), 1);
    assert_near(meta.material_hints[0].shading_shift, 1.0, 1e-6);
}

#[test]
fn vrm_metadata_with_a_wrong_type_fails_with_the_json_path() {
    let wrong =
        r#"{"extensions": {"VRM": {"humanoid": {"humanBones": [{"bone": "hips", "node": "2"}]}}}}"#;
    let error = assert_fails(extract(wrong), "extensions.VRM.humanoid.humanBones[0].node");
    assert_eq!(error.code, ErrorCode::InvalidData);

    let plain = extract(r#"{"nodes": []}"#).unwrap();
    assert_eq!(plain.version, None);
    assert!(plain.expressions.is_empty());
}

#[test]
fn raw_gltf_json_comes_from_text_or_a_glb_or_the_reason_it_cannot() {
    let glb = |json_bytes: u32, json: &str| {
        let header = [0x4654_6C67, 2, 0, json_bytes, 0x4E4F_534A];
        let mut bytes: Vec<u8> = header.into_iter().flat_map(u32::to_le_bytes).collect();
        bytes.extend_from_slice(json.as_bytes());
        bytes
    };
    let text = extract_raw_gltf_json(br#"{"asset": {}}"#).unwrap();
    assert!(text.get("asset").is_object());
    let binary = extract_raw_gltf_json(&glb(13, r#"{"asset": {}}"#)).unwrap();
    assert!(binary.get("asset").is_object());

    let folder = ContentFolder::new();
    let missing = folder.try_cook_model(&folder.path("none.gltf"), "engine://models/none");
    assert_fails(missing, "does not exist");
    assert_fails(extract_raw_gltf_json(b""), "is empty");
    assert_fails(
        extract_raw_gltf_json(b"[1, 2]"),
        "the glTF JSON is not an object",
    );
    assert_fails(
        extract_raw_gltf_json(b"{\"asset\":"),
        "the glTF JSON does not parse",
    );
    assert_fails(
        extract_raw_gltf_json(&glb(400, "{}")),
        "the GLB JSON chunk runs past the end of the file",
    );
}
