//! The fields of a material's look, in the words of `cook.json` rules and `.material.json` files.

use crate::format::{AlphaMode, MaterialRecord, PartRole, ShadingModel, toon_flag};
use plana_core::error::{Error, Result};
use plana_core::json::Json;

enum Field {
    ShadingModel,
    PartRole,
    AlphaMode,
    DoubleSided,
    /// A flag, and whether `true` clears it.
    ToonFlag(u32, bool),
    Number(fn(&mut MaterialRecord) -> &mut f32, f32, f32),
    /// Numbers and how few of them a rule may write; the others stay as they are.
    Numbers(fn(&mut MaterialRecord) -> &mut [f32], usize),
}
use Field::{Number, Numbers, ToonFlag};

const ANY: f32 = f32::INFINITY;

const FIELDS: [(&str, Field); 27] = [
    ("shading_model", Field::ShadingModel),
    ("role", Field::PartRole),
    ("base_color", Numbers(|look| &mut look.base_color, 3)),
    ("emissive_nits", Numbers(|look| &mut look.emissive_nits, 3)),
    ("metallic", Number(|look| &mut look.metallic, 0.0, 1.0)),
    ("roughness", Number(|look| &mut look.roughness, 0.0, 1.0)),
    (
        "normal_scale",
        Number(|look| &mut look.normal_scale, -ANY, ANY),
    ),
    (
        "occlusion_strength",
        Number(|look| &mut look.occlusion_strength, 0.0, 1.0),
    ),
    ("alpha_mode", Field::AlphaMode),
    (
        "alpha_cutoff",
        Number(|look| &mut look.alpha_cutoff, 0.0, 1.0),
    ),
    ("double_sided", Field::DoubleSided),
    ("outline", ToonFlag(toon_flag::DISABLE_OUTLINE, true)),
    (
        "see_through",
        ToonFlag(toon_flag::DISABLE_SEE_THROUGH, true),
    ),
    ("eye_parallax", ToonFlag(toon_flag::EYE_PARALLAX, false)),
    ("fabric_sheen", ToonFlag(toon_flag::FABRIC_SHEEN, false)),
    (
        "face_feature_map",
        ToonFlag(toon_flag::FACE_FEATURE_MAP, false),
    ),
    ("custom_params", Numbers(|look| &mut look.custom_params, 1)),
    ("toon_params", Numbers(|look| &mut look.toon_params, 1)),
    ("shade_color", Numbers(|look| &mut look.shade_color[..3], 1)),
    ("outline_color", Numbers(|look| &mut look.outline_color, 1)),
    ("ior", Number(|look| &mut look.ior, 0.0, ANY)),
    (
        "specular_factor",
        Number(|look| &mut look.specular_factor, 0.0, 1.0),
    ),
    (
        "specular_color",
        Numbers(|look| &mut look.specular_color, 1),
    ),
    ("clearcoat", Numbers(|look| &mut look.clearcoat, 1)),
    (
        "detail_uv_scale",
        Number(|look| &mut look.detail_uv_scale, -ANY, ANY),
    ),
    (
        "detail_normal_scale",
        Number(|look| &mut look.detail_normal_scale, -ANY, ANY),
    ),
    (
        "relief_depth_m",
        Number(|look| &mut look.relief_depth_m, 0.0, ANY),
    ),
];

pub fn is_material_rule_field(key: &str) -> bool {
    FIELDS.iter().any(|(name, _)| *name == key)
}

/// Rule files may write a name in any case ("toon").
fn parse_name<T: Copy>(value: &Json, all: &[T], names: &[&str]) -> std::result::Result<T, String> {
    let text = value.as_str().unwrap_or_default();
    let found = names
        .iter()
        .position(|name| name.eq_ignore_ascii_case(text));
    found
        .map(|index| all[index])
        .ok_or_else(|| format!("must be one of {}", names.join(", ")))
}

fn write_field(
    look: &mut MaterialRecord,
    field: &Field,
    value: &Json,
) -> std::result::Result<(), String> {
    let as_bool = || {
        value
            .as_bool()
            .ok_or_else(|| "must be true or false".to_owned())
    };
    match field {
        Field::ShadingModel => {
            look.shading_model = parse_name(value, ShadingModel::ALL, ShadingModel::NAMES)?
        }
        Field::PartRole => look.part_role = parse_name(value, PartRole::ALL, PartRole::NAMES)?,
        Field::AlphaMode => look.alpha_mode = parse_name(value, AlphaMode::ALL, AlphaMode::NAMES)?,
        Field::DoubleSided => look.double_sided = as_bool()?.into(),
        ToonFlag(flag, inverted) => {
            if as_bool()? == *inverted {
                look.toon_flags &= !flag;
            } else {
                look.toon_flags |= flag;
            }
        }
        Number(get, min, max) => {
            let number = value.as_f32().ok_or("must be a finite number")?;
            if !(*min..=*max).contains(&number) {
                return Err(format!("value {number} is out of range: {min} to {max}"));
            }
            *get(look) = number;
        }
        Numbers(get, min_count) => {
            let numbers = get(look);
            let elements = if value.is_array() {
                value.elements()
            } else {
                &[]
            };
            if elements.len() < *min_count || elements.len() > numbers.len() {
                return Err(format!(
                    "must have {min_count} to {} numbers",
                    numbers.len()
                ));
            }
            for (number, element) in numbers.iter_mut().zip(elements) {
                *number = element.as_f32().ok_or("must be finite numbers")?;
            }
        }
    }
    Ok(())
}

fn check_look(
    rule: &Json,
    look: &MaterialRecord,
) -> std::result::Result<(), (&'static str, String)> {
    if rule.contains("ior") && look.ior != 0.0 && look.ior < 1.0 {
        return Err(("ior", "must be 0 or at least 1".to_owned()));
    }
    if rule.contains("detail_uv_scale") && look.detail_uv_scale <= 0.0 {
        return Err(("detail_uv_scale", "must be greater than 0".to_owned()));
    }
    if look.relief_depth_m > 0.0
        && (look.alpha_mode != AlphaMode::Opaque || look.shading_model != ShadingModel::LitPbr)
    {
        return Err((
            "relief_depth_m",
            "needs shading_model LitPbr and alpha_mode Opaque, because the albedo's alpha is the height".to_owned(),
        ));
    }
    Ok(())
}

/// The look with the fields that the rule names; other keys of the rule are not looked at.
pub fn apply_material_rule(
    rule: &Json,
    look: &MaterialRecord,
    error_path: &str,
) -> Result<MaterialRecord> {
    let mut next = *look;
    let fail =
        |key: &str, message: String| Error::invalid(format!("{error_path}.{key}: {message}"));
    if !rule.is_object() {
        return Err(Error::invalid(format!("{error_path} must be an object")));
    }
    for (key, field) in &FIELDS {
        if let Some(value) = rule.find(key) {
            write_field(&mut next, field, value).map_err(|message| fail(key, message))?;
        }
    }
    check_look(rule, &next).map_err(|(key, message)| fail(key, message))?;
    if rule.contains("shade_color") {
        next.toon_flags |= toon_flag::HAS_SHADE_COLOR;
    }
    Ok(next)
}
