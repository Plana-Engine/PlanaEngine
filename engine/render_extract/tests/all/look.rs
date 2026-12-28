use plana_core::json::Json;
use plana_core::reflect::{FieldFilter, FieldInfo, FieldKind, Reflect};
use plana_render::settings::PostProcessSettings;
use plana_render_extract::{PostProcess, RenderTuning};

use crate::read;

/// A valid value of the field that differs from `value`.
fn other_value(field: &FieldInfo, value: &Json) -> Json {
    match field.kind {
        FieldKind::Bool => Json::from(value.as_bool() == Some(false)),
        FieldKind::Enum => {
            let is_other = |name: &&&str| value.as_str() != Some(**name);
            Json::from(*field.enum_names.iter().find(is_other).unwrap())
        }
        _ if value.is_array() => {
            let others = value.elements().iter();
            Json::Array(others.map(|number| other_number(field, number)).collect())
        }
        _ => other_number(field, value),
    }
}

fn other_number(field: &FieldInfo, number: &Json) -> Json {
    let lowest = field.minimum.unwrap_or(-7.0);
    let other = if number.as_f64() == Some(lowest) {
        field.maximum.unwrap_or(7.0)
    } else {
        lowest
    };
    if field.kind == FieldKind::U32 {
        Json::from(other as u32)
    } else {
        Json::from(other)
    }
}

fn check_reaches_settings<T: Reflect>(index: usize, apply: fn(&T, &mut PostProcessSettings)) {
    let settings_of = |look: &T| {
        let mut settings = PostProcessSettings::default();
        apply(look, &mut settings);
        settings
    };
    let field = &T::info().fields[index];
    let mut look = T::default();
    let before = settings_of(&look);
    let other = other_value(field, &read(&look, index));
    look.write_field(index, &other, FieldFilter::All).unwrap();
    assert_ne!(settings_of(&look), before, "{}", field.key);
}

#[test]
fn every_look_field_reaches_the_render_settings() {
    for (index, field) in PostProcess::info().fields.iter().enumerate() {
        // ColorLutCache reads the file this one names.
        if field.key != "lut_path" {
            check_reaches_settings(index, PostProcess::apply_to);
        }
    }
    // These set the scene's lights, decals and meshes.
    let of_scene = [
        "sun_shadow_map_resolution",
        "sun_shadow_cascade_split_blend",
        "local_shadow_max_lights",
        "local_shadow_atlas_resolution",
        "max_decals",
        "mesh_lod_distance_scale",
        "force_mesh_lod",
    ];
    for (index, field) in RenderTuning::info().fields.iter().enumerate() {
        if !of_scene.contains(&field.key) {
            check_reaches_settings(index, RenderTuning::apply_to);
        }
    }
}
