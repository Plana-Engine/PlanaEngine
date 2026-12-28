use plana_asset::format::{AlphaMode, MaterialRecord, PartRole, ShadingModel, toon_flag};
use plana_asset::material_rule::{apply_material_rule, describe_material, is_material_rule_field};
use plana_core::error::{ErrorCode, Result};
use plana_core::json::Json;

fn apply(rule: &str, material: &MaterialRecord) -> Result<MaterialRecord> {
    apply_material_rule(&Json::parse(rule.as_bytes()).unwrap(), material, "")
}

#[track_caller]
fn assert_refuses(rule: &str, material: &MaterialRecord, key: &str) {
    let error = apply(rule, material).unwrap_err();
    assert_eq!(error.code, ErrorCode::InvalidData);
    assert!(error.message.contains(key), "{error}");
}

#[test]
fn a_rule_sets_the_fields_that_it_names_and_a_material_describes_itself_as_a_rule() {
    let rule = r#"{
        "Match": "ignored by the rule fields", "ShadingModel": "toon", "Role": "hair", "Outline": false,
        "EyeParallax": true, "PaintedEyeHighlights": true, "CustomParams": [0.1, 0.9], "ShadingShift": -0.25,
        "OutlineWidthScale": 0.5, "ShadeColor": [0.2, 0.3, 0.4], "SkinUnderFabric": [0.8, 0.5, 0.4, 0.6], "Ior": 1.33, "SpecularColor": [1.0, 0.5], "Clearcoat": [0.8, 0.1],
        "DetailUvScale": 16.0, "BaseColor": [0.5, 0.25, 1.0], "Roughness": 0.3, "AlphaMode": "mask",
        "DoubleSided": true
    }"#;
    let material = apply(rule, &MaterialRecord::default()).unwrap();
    let expected = MaterialRecord {
        shading_model: ShadingModel::Toon,
        part_role: PartRole::Hair,
        toon_flags: toon_flag::DISABLE_OUTLINE
            | toon_flag::EYE_PARALLAX
            | toon_flag::PAINTED_EYE_HIGHLIGHTS
            | toon_flag::HAS_SHADE_COLOR,
        custom_params: [0.1, 0.9, 0.0, 0.0],
        shading_shift: -0.25,
        toon_params: [0.5, 1.0, 1.0, 1.0],
        shade_color: [0.2, 0.3, 0.4, 1.0],
        skin_under_fabric: [0.8, 0.5, 0.4, 0.6],
        ior: 1.33,
        specular_color: [1.0, 0.5, 1.0],
        clearcoat: [0.8, 0.1],
        detail_uv_scale: 16.0,
        base_color: [0.5, 0.25, 1.0, 1.0],
        roughness: 0.3,
        alpha_mode: AlphaMode::Mask,
        double_sided: 1,
        ..MaterialRecord::default()
    };
    assert_eq!(material, expected);

    let described = describe_material(&material);
    assert_eq!(described.str_or("Role", ""), "Hair");
    assert_eq!(described.str_or("ShadingModel", ""), "Toon");
    assert_eq!(described.str_or("AlphaMode", ""), "Mask");
    let copy = apply_material_rule(&described, &MaterialRecord::default(), "").unwrap();
    assert_eq!(copy, material);

    for (rule, key) in [
        (r#"{"Role": "Cloth", "Outline": 1}"#, "Outline"),
        (r#"{"CustomParams": []}"#, "CustomParams"),
        (r#"{"ShadingModel": "Hologram"}"#, "ShadingModel"),
        (r#"{"Ior": 0.5}"#, "Ior"),
        (r#"{"DetailUvScale": 0.0}"#, "DetailUvScale"),
        (r#"{"BaseColor": [1.0, 0.5]}"#, "BaseColor"),
        (r#"{"AlphaMode": "Translucent"}"#, "AlphaMode"),
        (r#"{"Roughness": 5.0}"#, "Roughness"),
        (r#"{"SpecularFactor": -0.1}"#, "SpecularFactor"),
    ] {
        assert_refuses(rule, &material, key);
    }
}

/// The alpha of the albedo cannot be coverage and height at once, also when a later rule changes only the other field.
#[test]
fn relief_needs_an_opaque_lit_material() {
    let relief = apply(r#"{"ReliefDepthM": 0.012}"#, &MaterialRecord::default()).unwrap();
    assert_eq!(relief.relief_depth_m, 0.012);
    assert!(describe_material(&relief).contains("ReliefDepthM"));
    for rule in [
        r#"{"AlphaMode": "Mask"}"#,
        r#"{"AlphaMode": "Blend"}"#,
        r#"{"ShadingModel": "Toon"}"#,
        r#"{"ReliefDepthM": -0.01}"#,
    ] {
        assert_refuses(rule, &relief, "ReliefDepthM");
    }
}

#[test]
fn texture_slots_and_match_are_no_rule_fields() {
    assert!(is_material_rule_field("OutlineWidthScale"));
    assert!(is_material_rule_field("Metallic"));
    for key in ["FaceSdf", "DetailNormal", "Match"] {
        assert!(!is_material_rule_field(key));
    }
}
