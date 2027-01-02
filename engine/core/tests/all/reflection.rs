use std::collections::BTreeMap;

use plana_core::angle::{Degrees, Radians};
use plana_core::error::{ErrorCode, Result};
use plana_core::json::Json;
use plana_core::math::{Quat, Vec2, Vec3, Vec4, WorldPosition};
use plana_core::person_id::PersonId;
use plana_core::reflect::{FieldFilter, FieldValue, TypeInfo, read_whole};
use plana_core::string_id::StringId;
use plana_core::{NamedEnum, Reflect, json_object};

use crate::{message, parse};

fn refusal<T: FieldValue>(value: impl Into<Json>) -> String {
    message(T::from_json(&value.into(), FieldFilter::All))
}
fn read<T: FieldValue>(value: impl Into<Json>) -> T {
    T::from_json(&value.into(), FieldFilter::All).unwrap()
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
    assert_eq!(
        refusal::<f64>(f64::INFINITY),
        "expected finite float64 number"
    );
    assert_eq!(refusal::<String>(3), "expected string");
    assert_eq!(refusal::<Vec2>(vec![1.0]), "expected [x, y] numeric array");
    assert_eq!(
        refusal::<Vec2>(vec![1.0, 1.0e300]),
        "expected finite [x, y] numeric array"
    );
    assert_eq!(
        refusal::<Vec3>(vec![1.0, 2.0]),
        "expected [x, y, z] numeric array"
    );
    assert_eq!(
        refusal::<Vec3>(vec![1.0, 2.0, 1.0e300]),
        "expected finite [x, y, z] numeric array"
    );
    assert_eq!(
        refusal::<Vec4>(vec![1.0, 2.0, 3.0]),
        "expected [x, y, z, w] numeric array"
    );
    assert_eq!(
        refusal::<Quat>("identity"),
        "expected [pitch, yaw, roll] in degrees (x, y, z axes, applied yaw, then pitch, then roll); a 4-number \
         quaternion is not accepted (convert old files with python scripts/content/migrate_scenes.py)"
    );
    assert_eq!(
        refusal::<Quat>(vec![0.0, 0.0, 1.0e300]),
        "expected finite [pitch, yaw, roll] in degrees"
    );
    assert_eq!(
        refusal::<WorldPosition>(vec![1.0, 2.0]),
        "expected [x, y, z] float64 world position array"
    );
    assert_eq!(
        refusal::<WorldPosition>(vec![1.0, 2.0, f64::INFINITY]),
        "expected finite float64 world coordinates"
    );
    assert_eq!(refusal::<PersonId>(42), "expected UUID string");
    assert_eq!(
        refusal::<PersonId>("not-a-uuid"),
        "invalid UUID format (expected 8-4-4-4-12 hex)"
    );
}

#[test]
fn a_rotation_written_and_read_back_is_the_same() {
    let first = read::<Quat>(vec![-36.8936, -136.5208, 12.25]);
    assert_eq!(
        Quat::from_json(
            &FieldValue::to_json(&first, FieldFilter::All),
            FieldFilter::All
        )
        .unwrap(),
        first
    );
    assert!(Quat::from_json(&Json::from(vec![1.0, 0.0, 0.0, 0.0]), FieldFilter::All).is_err());
}

#[derive(Clone, Debug, Reflect)]
struct BlockProbe {
    count: i32,
    #[field(default = 1.0, at_least = 0.0)]
    length_m: f32,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, NamedEnum)]
#[named_enum(snake_case)]
enum DoorState {
    #[default]
    Shut,
    HalfOpen,
}

#[derive(Clone, Debug, Reflect)]
struct FlagProbe {
    tunable: i32,
    #[field(transient)]
    in_memory: i32,
    #[field(transient, read_only)]
    telemetry: i32,
    #[field(range(0.0, 1.0))]
    weight: f32,
    state: DoorState,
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
    let error = telemetry.unwrap_err();
    assert_eq!(
        (error.code, &*error.message),
        (
            ErrorCode::Refused,
            "FlagProbe.telemetry: read-only runtime field"
        )
    );
    for name in ["in_memory", "telemetry"] {
        let error = message(patch(
            &mut probe,
            &format!(r#"{{"{name}": 3}}"#),
            FieldFilter::Saved,
        ));
        assert_eq!(
            error,
            format!("FlagProbe.{name}: transient field is not saved in files")
        );
    }
    assert_eq!((probe.telemetry, probe.in_memory, probe.tunable), (0, 0, 0));
    assert_eq!(
        message(patch(&mut probe, "[]", FieldFilter::All)),
        "FlagProbe: expected JSON object"
    );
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
        assert!(
            error.contains(expected),
            "'{error}' does not contain '{expected}'"
        );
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
    assert_eq!(
        (probe.kept.count, probe.kept.length_m, probe.delay_sec),
        (5, 3.0, None)
    );
}

#[test]
fn the_saved_form_leaves_transient_fields_out() {
    let saved = Reflect::to_json(&FlagProbe::default(), FieldFilter::Saved);
    assert!(
        saved.contains("tunable") && !saved.contains("in_memory") && !saved.contains("telemetry")
    );
}

#[derive(Clone, Debug, Reflect)]
struct Whole {
    #[field(required)]
    name: String,
    size: i32,
}

#[test]
fn a_whole_value_needs_its_required_fields() {
    let read = read_whole::<Whole>(&json_object! { "name": "door" }, FieldFilter::Saved).unwrap();
    assert_eq!((&*read.name, read.size), ("door", 0));
    assert!(
        message(read_whole::<Whole>(
            &json_object! { "size": 2 },
            FieldFilter::Saved
        ))
        .contains("name")
    );
}

#[test]
fn the_schema_says_what_a_field_takes() {
    let info: &TypeInfo = FlagProbe::info();
    let schema = info.json_schema();
    let property = |name| &schema["properties"][name];
    assert_eq!(property("telemetry")["readOnly"].as_bool(), Some(true));
    assert_eq!(property("in_memory")["x_transient"].as_bool(), Some(true));
    assert_eq!(property("weight")["maximum"].as_f64(), Some(1.0));
    assert_eq!(
        property("state")["enum"].to_compact_text(),
        r#"["shut","half_open"]"#
    );
}

#[derive(Clone, Debug, Reflect)]
struct Wheel {
    #[field(default = 0.5)]
    radius_m: f32,
    #[field(transient)]
    spin_rad_per_sec: f32,
}
#[derive(Clone, Debug, Reflect)]
struct Cart {
    front: Wheel,
    #[field(keeps_unnamed_entries)]
    kept: Wheel,
    others: Vec<Wheel>,
    spare: Option<Wheel>,
    by_name: BTreeMap<StringId, Wheel>,
}

#[test]
fn a_file_cannot_set_a_transient_field_of_a_value_inside_another() {
    const SPINNING: &str = r#"{"spin_rad_per_sec": 3.0}"#;
    for text in [
        format!(r#"{{"front": {SPINNING}}}"#),
        format!(r#"{{"kept": {SPINNING}}}"#),
        format!(r#"{{"others": [{SPINNING}]}}"#),
        format!(r#"{{"spare": {SPINNING}}}"#),
        format!(r#"{{"by_name": {{"left": {SPINNING}}}}}"#),
    ] {
        let error = message(Cart::default().patch(&parse(&text), FieldFilter::Saved));
        assert!(
            error.contains("spin_rad_per_sec: transient field"),
            "{text}: {error}"
        );
        Cart::default()
            .patch(&parse(&text), FieldFilter::All)
            .unwrap();
    }
}

#[test]
fn a_name_map_is_replaced_whole_and_names_the_entry_it_refuses() {
    type Limbs = BTreeMap<StringId, BlockProbe>;
    let limbs: Limbs = read(parse(r#"{"arm": {"length_m": 0.5}, "leg": {}}"#));
    assert_eq!(
        (limbs.len(), limbs[&StringId::new("arm")].length_m),
        (2, 0.5)
    );
    let expected =
        parse(r#"{"arm": {"count": 0, "length_m": 0.5}, "leg": {"count": 0, "length_m": 1.0}}"#);
    assert_eq!(FieldValue::to_json(&limbs, FieldFilter::Saved), expected);
    assert!(refusal::<Limbs>(Json::array()).contains("object"));
    assert!(refusal::<Limbs>(parse(r#"{"": {}}"#)).contains("name cannot be empty"));
    assert!(refusal::<Limbs>(parse(r#"{"tail": {"length_m": -2.0}}"#)).contains("tail"));

    let mut probe = FlagProbe {
        limbs,
        ..FlagProbe::default()
    };
    patch(&mut probe, r#"{"limbs": {"tail": {}}}"#, FieldFilter::All).unwrap();
    assert_eq!(
        probe
            .limbs
            .keys()
            .map(|name| name.text())
            .collect::<Vec<_>>(),
        ["tail"]
    );
    patch(&mut probe, r#"{"limbs": {}}"#, FieldFilter::All).unwrap();
    assert!(probe.limbs.is_empty());
}

#[derive(Clone, Debug, Reflect)]
struct Body {
    #[field(keeps_unnamed_entries)]
    limbs: BTreeMap<StringId, BlockProbe>,
}

#[test]
fn a_name_map_that_keeps_unnamed_entries_changes_only_what_is_named_at_every_depth() {
    let mut body = Body::default();
    for text in [
        r#"{"arm": {"length_m": 0.5}}"#,
        r#"{"leg": {"length_m": 2.0}}"#,
    ] {
        body.patch(&json_object! { "limbs": parse(text) }, FieldFilter::All)
            .unwrap();
    }
    assert!(
        body.patch(
            &parse(r#"{"limbs": {"tail": {"length_m": -1.0}}}"#),
            FieldFilter::All
        )
        .is_err()
    );
    assert_eq!(
        body.limbs
            .values()
            .map(|limb| limb.length_m)
            .fold(0.0, |sum, length| sum + length),
        2.5
    );
    body.patch(&parse(r#"{"limbs": {"arm": {}}}"#), FieldFilter::All)
        .unwrap();
    assert_eq!(
        (body.limbs.len(), body.limbs[&StringId::new("arm")].length_m),
        (2, 0.5)
    );
}

#[derive(Clone, Copy, Debug, Default, PartialEq, NamedEnum)]
enum Shape {
    #[default]
    Box,
    Sphere,
}
#[derive(Clone, Debug, Reflect)]
struct Lists {
    #[field(at_most = 10.0)]
    counts: Vec<u32>,
    #[field(at_least = 0.0)]
    points_m: Vec<Vec3>,
    names: Vec<StringId>,
    shape: Option<Shape>,
    #[field(range(0.01, 0.85))]
    near_m: f32,
    #[field(linear_color)]
    color: Vec3,
}

#[test]
fn a_list_is_refused_whole_and_its_schema_describes_the_elements() {
    let mut lists = Lists::default();
    let text = r#"{"counts": [1, 2, 3], "points_m": [[0.0, 1.0, 2.0], [3.0, 4.0, 5.0]], "names": ["door", "locked"]}"#;
    lists.patch(&parse(text), FieldFilter::All).unwrap();
    assert_eq!(
        (&*lists.counts, lists.points_m[1]),
        (&[1, 2, 3][..], Vec3::new(3.0, 4.0, 5.0))
    );
    assert_eq!(lists.names, ["door", "locked"].map(StringId::new));
    let written = Reflect::to_json(&lists, FieldFilter::Saved);
    for (key, value) in parse(text).members() {
        assert_eq!(&written[key], value);
    }
    for (bad, expected) in [
        (
            r#"{"names": ["ok", 7]}"#,
            "Lists.names: element 1: expected string",
        ),
        (
            r#"{"names": "not a list"}"#,
            "Lists.names: expected an array",
        ),
        (
            r#"{"counts": [1, 11]}"#,
            "Lists.counts: value 11 is out of range: allowed values are 10 or less",
        ),
        (
            r#"{"points_m": [[0.0, -1.0, 0.0]]}"#,
            "Lists.points_m: value -1.0 is out of range: allowed values are 0 or more",
        ),
        (
            r#"{"near_m": 0.9}"#,
            "Lists.near_m: value 0.9 is out of range: allowed range is 0.01 to 0.85",
        ),
        (
            r#"{"shape": "Cone"}"#,
            "Lists.shape: unknown name 'Cone' (known: Box, Sphere)",
        ),
    ] {
        assert_eq!(
            message(lists.patch(&parse(bad), FieldFilter::All)),
            expected
        );
    }
    assert_eq!((lists.counts.len(), lists.names.len()), (3, 2));

    let schema = Lists::info().json_schema();
    let property = |name| &schema["properties"][name];
    assert_eq!(property("names")["items"]["type"].as_str(), Some("string"));
    assert_eq!(property("counts")["items"]["maximum"].as_f64(), Some(10.0));
    assert_eq!(property("points_m")["items"]["maxItems"].as_i32(), Some(3));
    assert_eq!(
        property("points_m")["items"]["items"]["minimum"].as_f64(),
        Some(0.0)
    );
    assert_eq!(
        property("shape")["anyOf"][0]["enum"].to_compact_text(),
        r#"["Box","Sphere"]"#
    );
    assert_eq!(property("shape")["anyOf"][1]["type"].as_str(), Some("null"));
    assert_eq!(property("color")["x_linear_color"].as_bool(), Some(true));
    assert!(property("near_m")["x_linear_color"].is_null());
}

#[test]
fn a_float_at_a_decimal_limit_passes_the_limit_again_when_it_is_written_back() {
    for limit in [0.01, 0.85] {
        let written = Reflect::to_json(
            &Lists {
                near_m: limit,
                ..Lists::default()
            },
            FieldFilter::All,
        );
        let mut read = Lists::default();
        read.patch(&written, FieldFilter::All).unwrap();
        assert_eq!(read.near_m, limit);
    }
}

#[test]
fn an_enum_goes_by_its_names() {
    assert_eq!(
        (Shape::Sphere.name(), Shape::from_name("Box")),
        ("Sphere", Some(Shape::Box))
    );
    assert_eq!(["sphere", "Count", ""].map(Shape::from_name), [None; 3]);
    assert_eq!(refusal::<Shape>(1), "expected an enum name string");
}

#[derive(Clone, Debug, Reflect)]
struct Bloom {
    #[field(default = 0.5, range(0.0, 1.0))]
    strength: f32,
    #[field(transient)]
    seen: u32,
}

#[derive(Clone, Debug, Reflect)]
struct Look {
    first: bool,
    #[field(flatten)]
    bloom: Bloom,
    between: i32,
    #[field(flatten)]
    glare: Bloom,
    last: u32,
}

#[test]
fn a_flattened_struct_gives_its_fields_to_the_outer_one() {
    let mut look = Look::default();
    look.patch(
        &parse(r#"{"bloom.strength": 0.25, "between": -1, "glare.seen": 3, "last": 4}"#),
        FieldFilter::All,
    )
    .unwrap();
    assert_eq!((look.bloom.strength, look.glare.strength), (0.25, 0.5));
    assert_eq!((look.between, look.glare.seen, look.last), (-1, 3, 4));
    assert_eq!(
        Reflect::to_json(&look, FieldFilter::Saved),
        parse(
            r#"{"first": false, "bloom.strength": 0.25, "between": -1, "glare.strength": 0.5, "last": 4}"#
        )
    );
    assert_eq!(
        message(look.patch(&parse(r#"{"glare.strength": 2}"#), FieldFilter::All)),
        "Look.glare.strength: value 2 is out of range: allowed range is 0 to 1"
    );
}

#[derive(Clone, Debug, Reflect)]
struct Grading {
    /// How strong the colors are.
    #[field(default = 1.0, range(0, 2), advanced)]
    saturation: f32,
}

#[derive(Clone, Debug, Reflect)]
struct GradingOverrides {
    #[field(overrides = Grading)]
    saturation: Option<f32>,
}

#[test]
fn an_override_has_the_meaning_and_limits_of_the_field_it_replaces() {
    let replaced = &Grading::info().fields[0];
    let field = &GradingOverrides::info().fields[0];
    assert_eq!(field.description, replaced.description);
    assert_eq!(field.value_when_set, Some(Json::from(1.0)));

    let mut overrides = GradingOverrides::default();
    let mut set = |text| {
        let patch = parse(text);
        let accepted = overrides.patch(&patch, FieldFilter::All).is_ok();
        (accepted, overrides.saturation)
    };
    assert_eq!(set(r#"{"saturation": 3.0}"#), (false, None));
    assert_eq!(set(r#"{"saturation": 0.5}"#), (true, Some(0.5)));
    assert_eq!(set(r#"{"saturation": null}"#), (true, None));
}

#[test]
fn exact_json_has_every_bit_of_a_rotation() {
    use plana_core::math::Quat;
    use plana_core::reflect::FieldValue as _;
    let turned = Quat::from_xyzw(1e-9, -0.0, 0.600_000_1, 0.799_999_9);
    let read = |filter| {
        let text = turned.to_json(filter).to_compact_text();
        Quat::from_json(&Json::parse(text.as_bytes()).unwrap(), filter).unwrap()
    };
    let bits = |rotation: Quat| rotation.to_array().map(f32::to_bits);
    assert_eq!(bits(read(FieldFilter::Exact)), bits(turned));
    assert_ne!(bits(read(FieldFilter::All)), bits(turned));
}
