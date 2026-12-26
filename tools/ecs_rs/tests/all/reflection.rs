use std::collections::BTreeMap;

use plana_ecs::angle::{Degrees, Radians};
use plana_ecs::entity::EntityRef;
use plana_ecs::error::{ErrorCode, Result};
use plana_ecs::json::Json;
use plana_ecs::math::{Quat, Vec2, Vec3, Vec4, WorldPosition};
use plana_ecs::reflect::{FieldFilter, FieldValue, Reflect, TypeInfo, read_whole};
use plana_ecs::string_id::StringId;
use plana_ecs::{Reflect, json_object};

use crate::{fails, message, parse};

fn refusal<T: FieldValue>(value: impl Into<Json>) -> String {
    message(T::from_json(&value.into()))
}
fn read<T: FieldValue>(value: impl Into<Json>) -> T {
    T::from_json(&value.into()).unwrap()
}

#[test]
fn values_of_the_wrong_type_or_range_are_refused_by_name() {
    assert_eq!(refusal::<bool>(1), "expected boolean");
    assert_eq!(refusal::<i32>(1.5), "expected 32-bit signed integer");
    assert_eq!(refusal::<u32>(1.5), "expected non-negative 32-bit integer");
    assert_eq!(refusal::<i64>("7"), "expected 64-bit signed integer");
    assert_eq!(refusal::<u64>(-1), "expected non-negative 64-bit integer");
    assert_eq!(refusal::<u64>(0.5), "expected non-negative 64-bit integer");
    assert_eq!(read::<u64>(1_u64 << 40), 1 << 40);
    assert_eq!(refusal::<Degrees>("90"), "expected angle number");
    assert_eq!(refusal::<Radians>(1.0e300), "expected finite angle number");
    assert_eq!(read::<Radians>(0.5).0, 0.5);
    assert_eq!(refusal::<f32>(1.0e300), "expected finite float32 number");
    assert_eq!(refusal::<f64>(true), "expected float64 number");
    assert_eq!(refusal::<f64>(f64::INFINITY), "expected finite float64 number");
    assert_eq!(refusal::<String>(3), "expected string");
    assert_eq!(refusal::<Vec2>(vec![1.0]), "expected [x, y] numeric array");
    assert_eq!(refusal::<Vec2>(vec![1.0, 1.0e300]), "expected finite [x, y] numeric array");
    assert_eq!(refusal::<Vec3>(vec![1.0, 2.0]), "expected [x, y, z] numeric array");
    assert_eq!(refusal::<Vec3>(vec![1.0, 2.0, 1.0e300]), "expected finite [x, y, z] numeric array");
    assert_eq!(refusal::<Vec4>(vec![1.0, 2.0, 3.0]), "expected [x, y, z, w] numeric array");
    assert_eq!(
        refusal::<Quat>("identity"),
        "expected [pitch, yaw, roll] in degrees (x, y, z axes, applied yaw, then pitch, then roll); a 4-number \
         quaternion is not accepted (convert old files with python scripts/content/migrate_scenes.py)"
    );
    assert_eq!(refusal::<Quat>(vec![0.0, 0.0, 1.0e300]), "expected finite [pitch, yaw, roll] in degrees");
    assert_eq!(refusal::<WorldPosition>(vec![1.0, 2.0]), "expected [x, y, z] float64 world position array");
    assert_eq!(
        refusal::<WorldPosition>(vec![1.0, 2.0, f64::INFINITY]),
        "expected finite float64 world coordinates"
    );
    assert_eq!(refusal::<EntityRef>(42), "expected UUID string");
    assert_eq!(refusal::<EntityRef>("not-a-uuid"), "invalid UUID format (expected 8-4-4-4-12 hex)");
}

#[test]
fn a_rotation_written_and_read_back_is_the_same() {
    let first = read::<Quat>(vec![-36.8936, -136.5208, 12.25]);
    assert_eq!(Quat::from_json(&FieldValue::to_json(&first, FieldFilter::All)).unwrap(), first);
    assert!(Quat::from_json(&Json::from(vec![1.0, 0.0, 0.0, 0.0])).is_err());
}

#[derive(Clone, Debug, Reflect)]
struct BlockProbe {
    count: i32,
    #[field(default = 1.0, at_least = 0.0)]
    length_m: f32,
}

#[derive(Clone, Debug, Reflect)]
struct FlagProbe {
    tunable: i32,
    #[field(transient)]
    in_memory: i32,
    #[field(read_only)]
    telemetry: i32,
    #[field(range(0.0, 1.0))]
    weight: f32,
    #[field(one_of("on", "off"))]
    state: String,
    block: BlockProbe,
    #[field(keeps_unnamed_entries)]
    kept: BlockProbe,
    limbs: BTreeMap<StringId, BlockProbe>,
    parts: Vec<BlockProbe>,
    #[field(at_least = 0.0)]
    delay_sec: Option<f32>,
}

fn patch(probe: &mut FlagProbe, text: &str, filter: FieldFilter) -> Result<()> {
    probe.patch(&parse(text), filter)
}

#[test]
fn a_patch_may_not_write_every_field() {
    let mut probe = FlagProbe::default();
    let telemetry = patch(&mut probe, r#"{"telemetry": 3}"#, FieldFilter::Editable);
    fails(telemetry, ErrorCode::Refused, "FlagProbe.telemetry: read-only runtime field");
    for name in ["in_memory", "telemetry"] {
        let error = message(patch(&mut probe, &format!(r#"{{"{name}": 3}}"#), FieldFilter::Saved));
        assert_eq!(error, format!("FlagProbe.{name}: transient field is not saved in files"));
    }
    assert_eq!((probe.telemetry, probe.in_memory, probe.tunable), (0, 0, 0));
    assert_eq!(message(patch(&mut probe, "[]", FieldFilter::All)), "FlagProbe: expected JSON object");
}

#[test]
fn a_refused_patch_names_the_place_and_changes_nothing() {
    let mut probe = FlagProbe::default();
    let before = Reflect::to_json(&probe, FieldFilter::All);
    for (text, expected) in [
        (r#"{"block": {"count": "many"}}"#, "FlagProbe.block"),
        (r#"{"tunable": 4, "weight": 2.0}"#, "FlagProbe.weight"),
        (r#"{"state": "ajar"}"#, "FlagProbe.state"),
        (r#"{"tunabel": 1}"#, "tunabel"),
        (r#"{"limbs": {"arm": {"length_m": -1.0}}}"#, "arm"),
        (r#"{"parts": [{"count": 1}, {"count": true}]}"#, "1"),
        (r#"{"delay_sec": -1.0}"#, "FlagProbe.delay_sec"),
    ] {
        let error = message(patch(&mut probe, text, FieldFilter::All));
        assert!(error.contains(expected), "'{error}' does not contain '{expected}'");
        assert_eq!(Reflect::to_json(&probe, FieldFilter::All), before);
    }
}

#[test]
fn a_patch_of_a_struct_keeps_what_it_does_not_name_only_when_the_field_says_so() {
    let mut probe = FlagProbe::default();
    for text in [
        r#"{"block": {"count": 5}, "kept": {"count": 5}, "delay_sec": 2.0}"#,
        r#"{"block": {"length_m": 3.0}, "kept": {"length_m": 3.0}, "delay_sec": null}"#,
    ] {
        patch(&mut probe, text, FieldFilter::All).unwrap();
    }
    assert_eq!((probe.block.count, probe.block.length_m), (0, 3.0));
    assert_eq!((probe.kept.count, probe.kept.length_m, probe.delay_sec), (5, 3.0, None));
}

#[test]
fn the_saved_form_leaves_transient_fields_out() {
    let saved = Reflect::to_json(&FlagProbe::default(), FieldFilter::Saved);
    assert!(saved.contains("tunable") && !saved.contains("in_memory") && !saved.contains("telemetry"));
}

#[derive(Clone, Debug, Reflect)]
struct Whole {
    #[field(required)]
    name: String,
    size: i32,
}

#[test]
fn a_whole_value_needs_its_required_fields() {
    let read = read_whole::<Whole>(&json_object! { "name": "door" }).unwrap();
    assert_eq!((&*read.name, read.size), ("door", 0));
    assert!(message(read_whole::<Whole>(&json_object! { "size": 2 })).contains("name"));
}

#[test]
fn the_schema_says_what_a_field_takes() {
    let info: &TypeInfo = FlagProbe::info();
    let schema = info.json_schema();
    let property = |name| schema.get("properties").get(name);
    assert_eq!(property("telemetry").get("readOnly").as_bool(), Some(true));
    assert_eq!(property("in_memory").get("x_transient").as_bool(), Some(true));
    assert_eq!(property("weight").get("maximum").as_f64(), Some(1.0));
    assert_eq!(property("state").get("enum").to_compact_text(), r#"["on","off"]"#);
}
