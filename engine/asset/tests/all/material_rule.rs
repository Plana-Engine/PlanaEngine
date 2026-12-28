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
        "match": "ignored by the rule fields", "shading_model": "toon", "role": "hair", "outline": false,
        "eye_parallax": true, "painted_eye_highlights": true, "custom_params": [0.1, 0.9], "shading_shift": -0.25,
        "outline_width_scale": 0.5, "shade_color": [0.2, 0.3, 0.4], "skin_under_fabric": [0.8, 0.5, 0.4, 0.6], "ior": 1.33, "specular_color": [1.0, 0.5], "clearcoat": [0.8, 0.1],
        "detail_uv_scale": 16.0, "base_color": [0.5, 0.25, 1.0], "roughness": 0.3, "alpha_mode": "mask",
        "double_sided": true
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
    assert_eq!(described.str_or("role", ""), "Hair");
    assert_eq!(described.str_or("shading_model", ""), "Toon");
    assert_eq!(described.str_or("alpha_mode", ""), "Mask");
    let copy = apply_material_rule(&described, &MaterialRecord::default(), "").unwrap();
    assert_eq!(copy, material);

    for (rule, key) in [
        (r#"{"role": "Cloth", "outline": 1}"#, "outline"),
        (r#"{"custom_params": []}"#, "custom_params"),
        (r#"{"shading_model": "Hologram"}"#, "shading_model"),
        (r#"{"ior": 0.5}"#, "ior"),
        (r#"{"detail_uv_scale": 0.0}"#, "detail_uv_scale"),
        (r#"{"base_color": [1.0, 0.5]}"#, "base_color"),
        (r#"{"alpha_mode": "Translucent"}"#, "alpha_mode"),
        (r#"{"roughness": 5.0}"#, "roughness"),
        (r#"{"specular_factor": -0.1}"#, "specular_factor"),
    ] {
        assert_refuses(rule, &material, key);
    }
}

/// The alpha of the albedo cannot be coverage and height at once, also when a later rule changes only the other field.
#[test]
fn relief_needs_an_opaque_lit_material() {
    let relief = apply(r#"{"relief_depth_m": 0.012}"#, &MaterialRecord::default()).unwrap();
    assert_eq!(relief.relief_depth_m, 0.012);
    assert!(describe_material(&relief).contains("relief_depth_m"));
    for rule in [
        r#"{"alpha_mode": "Mask"}"#,
        r#"{"alpha_mode": "Blend"}"#,
        r#"{"shading_model": "Toon"}"#,
        r#"{"relief_depth_m": -0.01}"#,
    ] {
        assert_refuses(rule, &relief, "relief_depth_m");
    }
}

#[test]
fn texture_slots_and_match_are_no_rule_fields() {
    assert!(is_material_rule_field("outline_width_scale"));
    assert!(is_material_rule_field("metallic"));
    for key in ["FaceSdf", "DetailNormal", "match"] {
        assert!(!is_material_rule_field(key));
    }
}
