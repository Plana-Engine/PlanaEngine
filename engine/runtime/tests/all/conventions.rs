//! What holds for every component, tuning and message of the engine.

use std::collections::BTreeSet;

use plana_core::json::Json;
use plana_core::reflect::{FieldFilter, FieldKind, TypeInfo};
use plana_world::scene::{load_scene, scene_to_json};
use plana_world::world::World;

use crate::arena::Play;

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

/// The unit is what the game means by it, or the angle's type says it.
const ALLOWED_WITHOUT_UNIT: [&str; 8] = [
    "NodeRuntime.DrawRotation",
    "Slider.Max",
    "Slider.Min",
    "Slider.Step",
    "Slider.Value",
    "UiOpacity.Value",
    "UiRadialFill.Start",
    "UiTransform.Rotation",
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

fn engine_world() -> World {
    let mut play = Play::new();
    play.open_empty_scene("empty").unwrap();
    std::mem::replace(&mut play.world, World::new(1))
}

fn all_types() -> Vec<&'static TypeInfo> {
    let world = engine_world();
    let mut types = world.component_types();
    types.extend(world.tunings().iter().map(|tuning| tuning.info));
    types.extend(world.message_types());
    assert!(types.len() > 100, "only {} types", types.len());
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
        .filter(|name| !ALLOWED_WITHOUT_UNIT.contains(&name.as_str()))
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

/// What such a component is for is in a field without a default.
const NEEDS_A_VALUE: [&str; 1] = ["UiList"];

#[test]
fn every_component_type_describes_itself_well() {
    let world = engine_world();
    let mut probe_world = World::new(1);
    let probe = probe_world.spawn("Probe");
    let mut names = BTreeSet::new();
    for info in world.component_types() {
        assert!(names.insert(info.name), "{} is there twice", info.name);
        let mut keys = BTreeSet::new();
        for field in &info.fields {
            let name = format!("{}.{}", info.name, field.key);
            assert!(!field.key.is_empty() && keys.insert(field.key), "{name}");
            assert!(
                field.kind != FieldKind::Enum || !field.enum_names.is_empty(),
                "{name}"
            );
        }
        let toggles = info
            .fields
            .iter()
            .filter(|field| field.kind == FieldKind::Bool && field.key.starts_with("Enable"));
        assert!(
            toggles.filter(|field| field.key != "Enabled").count() <= 1,
            "{} switches several features: each is a component of its own",
            info.name
        );
        if NEEDS_A_VALUE.contains(&info.name) {
            continue;
        }
        let mut fresh = world.pool_by_name(info.name).unwrap().clone_empty();
        fresh.add_default_if_missing(probe);
        let defaults = fresh.read_json(probe, FieldFilter::Saved).unwrap();
        fresh
            .patched(probe, &defaults, FieldFilter::Saved)
            .unwrap_or_else(|error| panic!("{} refuses its defaults: {error}", info.name));
    }
}

#[test]
fn an_entity_with_every_component_saves_and_loads_the_same() {
    let mut world = engine_world();
    let types = world.component_types();
    let mut whole = Json::object();
    for info in &types {
        if world.pool_by_name(info.name).unwrap().is_editable() {
            whole.set(info.name, Json::object());
        }
    }
    let conflicting = types.iter().flat_map(|info| info.conflicting_components);
    conflicting.for_each(|name| whole.remove(name));
    for name in NEEDS_A_VALUE
        .iter()
        .chain(&["Prefab", "ChildOf", "BoneSocket"])
    {
        whole.remove(name);
    }
    let has_all = |whole: &Json, info: &TypeInfo| {
        let mut required = info.required_components.iter();
        required.all(|name| whole.contains(name))
    };
    while let Some(info) = types
        .iter()
        .find(|info| whole.contains(info.name) && !has_all(&whole, info))
    {
        whole.remove(info.name);
    }
    let probe = world.spawn("Probe");
    world
        .patch_components_json(probe, &whole, FieldFilter::All)
        .unwrap();
    let scene = scene_to_json(&world);
    let mut reloaded = engine_world();
    load_scene(&mut reloaded, &scene).unwrap();
    assert_eq!(
        scene_to_json(&reloaded).to_canonical_text(),
        scene.to_canonical_text()
    );
}
