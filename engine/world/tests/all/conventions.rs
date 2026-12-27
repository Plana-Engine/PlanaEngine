//! What holds for every component and tuning of the engine.

use plana_core::json_object;
use plana_core::reflect::{FieldFilter, FieldKind, Reflect, TypeInfo};
use plana_world::components::{Projection, SpotLight};

use crate::{Content, message};

const UNITS: [&str; 31] = [
    "M",
    "Mm",
    "Kg",
    "Sec",
    "Ms",
    "Deg",
    "Rad",
    "Mps",
    "Mps2",
    "Kmh",
    "Hz",
    "Nm",
    "N",
    "Ns",
    "Rpm",
    "Ev",
    "Ev100",
    "Lux",
    "Lm",
    "Nits",
    "Pixels",
    "Frames",
    "Ticks",
    "PerSec",
    "PerM",
    "PerMps",
    "FStop",
    "Db",
    "Uv",
    "Ndc",
    "DegPerUnit",
];
const UNITLESS: [&str; 30] = [
    "Scale",
    "Ratio",
    "Strength",
    "Factor",
    "Multiplier",
    "Coefficient",
    "Weight",
    "Fraction",
    "Blend",
    "Alpha",
    "Exponent",
    "Saturation",
    "Tint",
    "Color",
    "Opacity",
    "Albedo",
    "Phase",
    "Input",
    "Direction",
    "Axis",
    "Normal",
    "Contrast",
    "Friction",
    "Restitution",
    "Deadzone",
    "Pivot",
    "Split",
    "Roughness",
    "Params",
    "Anisotropy",
];

/// Whether the last one to three words of the key are a known unit.
fn names_its_unit(key: &str) -> bool {
    let word_starts: Vec<usize> = key
        .char_indices()
        .filter(|(_, c)| c.is_ascii_uppercase())
        .map(|(at, _)| at)
        .collect();
    word_starts
        .iter()
        .rev()
        .take(3)
        .any(|&at| UNITS.contains(&&key[at..]) || UNITLESS.contains(&&key[at..]))
}

fn all_types() -> Vec<&'static TypeInfo> {
    let world = Content::new(&[]).world;
    let mut types = world.component_types();
    types.extend(world.tunings().iter().map(|tuning| tuning.info));
    types.extend(world.message_types());
    assert!(types.len() > 40, "only {} types", types.len());
    types
}

#[test]
fn every_measurement_names_its_unit() {
    use FieldKind::{Float32, Float64, Vector2, Vector3, Vector4};
    let measured = [Float32, Float64, Vector2, Vector3, Vector4];
    let missing: Vec<String> = all_types()
        .iter()
        .flat_map(|info| info.fields.iter().map(|field| (info.name, field)))
        .filter(|(_, field)| measured.contains(&field.kind) && !names_its_unit(field.key))
        .map(|(name, field)| format!("{name}.{}", field.key))
        .collect();
    assert_eq!(
        missing,
        Vec::<String>::new(),
        "end the name with a unit of UNITS or a word of UNITLESS"
    );
}

#[test]
fn every_saved_color_is_marked_so_that_the_editor_shows_its_color_picker() {
    let unmarked: Vec<String> = all_types()
        .iter()
        .flat_map(|info| info.fields.iter().map(|field| (info.name, field)))
        .filter(|(_, field)| matches!(field.kind, FieldKind::Vector3 | FieldKind::Vector4))
        .filter(|(_, field)| {
            ["Color", "Tint", "Albedo"]
                .iter()
                .any(|end| field.key.ends_with(end))
        })
        .filter(|(_, field)| !field.flags.linear_color && field.passes(FieldFilter::Saved))
        .map(|(name, field)| format!("{name}.{}", field.key))
        .collect();
    assert_eq!(
        unmarked,
        Vec::<String>::new(),
        "add linear_color to the field"
    );
}

#[test]
fn fields_with_physical_limits_declare_them() {
    let limits = |info: &TypeInfo, key: &str| {
        let field = info.find_field(key).unwrap();
        (field.minimum, field.maximum)
    };
    assert_eq!(
        limits(SpotLight::info(), "OuterConeDeg"),
        (Some(0.0), Some(90.0))
    );
    assert_eq!(limits(SpotLight::info(), "IntensityLm").0, Some(0.0));
    let (narrowest, widest) = limits(Projection::info(), "FovYDeg");
    assert!(narrowest > Some(0.0) && widest < Some(180.0) && widest.is_some());
    let error = message(
        SpotLight::default().patch(&json_object! { "OuterConeDeg": 120.0 }, FieldFilter::All),
    );
    assert!(error.contains("allowed range is 0 to 90"), "{error}");
}
