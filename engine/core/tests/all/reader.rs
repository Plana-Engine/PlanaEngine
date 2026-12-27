use plana_core::NamedEnum;
use plana_core::error::Result;
use plana_core::math::Vec4;
use plana_core::reader::{JsonObjectReader, read_object, read_object_allowing_unknown};

use crate::{message, parse};

/// What reading `text` with `read` fails with.
fn refusal(text: &str, path: &str, read: impl FnOnce(&mut JsonObjectReader)) -> String {
    let object = parse(text);
    let mut reader = JsonObjectReader::new(&object, path);
    read(&mut reader);
    message(reader.finish())
}

#[test]
fn known_keys_are_read_and_absent_ones_keep_their_defaults() {
    let object = parse(
        r#"{"F64": 2.5, "I32": -7, "U64": 5000000000, "Color": [0.1, 0.2, 0.3, 1.0], "Weights": [0.5, 1.5],
            "Offsets": [-1, 2], "Indices": [3, 4, 5]}"#,
    );
    let mut reader = JsonObjectReader::new(&object, "sample");
    let (mut f64, mut i32, mut u64, mut color, mut absent) =
        (0.0_f64, 0_i32, 0_u64, Vec4::ZERO, 9.0_f32);
    let (mut weights, mut offsets, mut indices) =
        (Vec::<f32>::new(), Vec::<i32>::new(), Vec::<u32>::new());
    reader.read("F64", &mut f64);
    reader.read("I32", &mut i32);
    reader.read("U64", &mut u64);
    reader.read("Color", &mut color);
    reader.read("Weights", &mut weights);
    reader.read("Offsets", &mut offsets);
    reader.read("Indices", &mut indices);
    reader.read("Absent", &mut absent);
    reader.finish().unwrap();
    assert_eq!((f64, i32, u64, absent), (2.5, -7, 5_000_000_000, 9.0));
    assert_eq!(color, Vec4::new(0.1, 0.2, 0.3, 1.0));
    assert_eq!(
        (weights, offsets, indices),
        (vec![0.5, 1.5], vec![-1, 2], vec![3, 4, 5])
    );
}

#[test]
fn wrong_types_and_numbers_out_of_range_are_refused() {
    let mut indices = vec![1_u32];
    let mixed = refusal(r#"{"Indices": [1, -2]}"#, "mesh", |reader| {
        reader.read("Indices", &mut indices);
    });
    assert_eq!(
        mixed,
        "mesh.Indices: must be an array of integers from 0 to 4294967295"
    );
    assert_eq!(indices, [1]);
    let too_big = refusal(r#"{"Value": 3000000000}"#, "limits", |reader| {
        reader.read("Value", &mut 0_i32);
    });
    assert_eq!(
        too_big,
        "limits.Value: must be an integer from -2147483648 to 2147483647"
    );
}

#[derive(Clone, Copy, Debug, Default, PartialEq, NamedEnum)]
enum Gait {
    #[default]
    Walk,
    Run,
}

#[test]
fn an_enum_is_read_by_name_and_an_error_lists_the_names() {
    let object = parse(r#"{"Gait": "Run"}"#);
    let mut reader = JsonObjectReader::new(&object, "graph");
    let mut gait = Gait::Walk;
    reader.read("Gait", &mut gait);
    reader.finish().unwrap();
    assert_eq!(gait, Gait::Run);
    let mut read = |text| refusal(text, "graph", |reader| reader.read("Gait", &mut gait));
    assert_eq!(
        read(r#"{"Gait": "Count"}"#),
        "graph.Gait: unknown value 'Count' (known: Walk, Run)"
    );
    assert_eq!(read(r#"{"Gait": 1}"#), "graph.Gait: must be a string");
}

#[test]
fn an_optional_key_tells_absent_from_present() {
    let object = parse(r#"{"Present": 0.0, "Gait": "Walk", "Null": null}"#);
    let mut reader = JsonObjectReader::new(&object, "options");
    assert_eq!(
        ["Present", "Absent", "Null"].map(|key| reader.read_optional::<f32>(key)),
        [Some(0.0), None, None]
    );
    assert_eq!(reader.read_optional("Gait"), Some(Gait::Walk));
    reader.finish().unwrap();
    let wrong = refusal(r#"{"Value": "x"}"#, "options", |reader| {
        assert_eq!(reader.read_optional::<f32>("Value"), None);
    });
    assert_eq!(wrong, "options.Value: must be a finite number");
}

fn read_items(reader: &mut JsonObjectReader) -> Vec<(String, f32)> {
    let mut items = Vec::new();
    reader.read_array("Items", |reader| {
        let mut item = (String::new(), 1.0);
        reader.read_required("Clip", &mut item.0);
        reader.read("Weight", &mut item.1);
        items.push(item);
    });
    items
}

#[test]
fn nested_objects_and_arrays_report_full_paths() {
    let object =
        parse(r#"{"Blend": {"Sec": 0.2}, "Items": [{"Clip": "a"}, {"Clip": "b", "Weight": 0.5}]}"#);
    let mut reader = JsonObjectReader::new(&object, "graph");
    let mut blend_sec = 0.0_f32;
    reader.read_object("Blend", |blend| blend.read("Sec", &mut blend_sec));
    assert_eq!(
        read_items(&mut reader),
        [("a".to_owned(), 1.0), ("b".to_owned(), 0.5)]
    );
    reader.finish().unwrap();
    assert_eq!(blend_sec, 0.2);

    for (text, expected) in [
        (
            r#"{"Items": [{"Clip": "a"}, {"Clip": "b", "Wieght": 0.5}]}"#,
            "graph.Items[1]: unknown key 'Wieght' (known: Clip, Weight)",
        ),
        (r#"{"Items": [{}]}"#, "graph.Items[0].Clip: is required"),
        (r#"{"Items": [1]}"#, "graph.Items[0] must be an object"),
        (r#"{"Items": 2}"#, "graph.Items: must be an array"),
    ] {
        assert_eq!(
            refusal(text, "graph", |reader| _ = read_items(reader)),
            expected
        );
    }
    let not_object = refusal(r#"{"Blend": 2}"#, "graph", |reader| {
        reader.read_object("Blend", |_| {});
    });
    assert_eq!(not_object, "graph.Blend: must be an object");
}

#[test]
fn unknown_keys_pass_only_when_the_file_may_hold_them() {
    let object = parse(r#"{"Name": "hair", "Vendor": {"X": 1}, "Inner": {"Extra": 1}}"#);
    let mut reader = JsonObjectReader::allowing_unknown(&object, "spring");
    let mut name = String::new();
    reader.read("Name", &mut name);
    reader.read_object("Inner", |_| {});
    reader.finish().unwrap();
    assert_eq!(name, "hair");
    let strict = refusal(r#"{"Name": "hair", "Vendor": 1}"#, "spring", |reader| {
        reader.read("Name", &mut name);
    });
    assert_eq!(strict, "spring: unknown key 'Vendor' (known: Name)");
}

#[test]
fn an_object_of_any_keys_is_read_key_by_key() {
    let object = parse(r#"{"2": 0.5, "7": 1.0}"#);
    let mut reader = JsonObjectReader::new(&object, "morph");
    let weights: Vec<(&String, Option<f32>)> = reader
        .keys()
        .collect::<Vec<_>>()
        .into_iter()
        .map(|key| (key, reader.read_optional(key)))
        .collect();
    reader.finish().unwrap();
    assert_eq!(
        weights,
        [(&"2".to_owned(), Some(0.5)), (&"7".to_owned(), Some(1.0))]
    );
}

type Reader<'a> = JsonObjectReader<'a>;

fn read_clip(item: &Reader) -> Result<(String, f32)> {
    Ok((item.required("Clip")?, item.get_or("Weight", 1.0)?))
}

#[test]
fn values_come_back_as_results() {
    let file = parse(
        r#"{"Name": "run", "Null": null, "Blend": {"Sec": 0.2}, "Items": [{"Clip": "a"}, {"Clip": "b", "Weight": 0.5}]}"#,
    );
    let read = |graph: &Reader| {
        assert_eq!(graph.required::<String>("Name")?, "run");
        assert_eq!(graph.get::<f32>("Absent")?, None);
        assert_eq!(graph.get_nullable::<f32>("Null")?, None);
        assert_eq!(graph.get_or_default::<u32>("Absent")?, 0);
        assert_eq!(graph.object("Absent", read_clip)?, None);
        assert_eq!(graph.array("Absent", read_clip)?.len(), 0);
        let sec = graph.object("Blend", |blend| blend.get_or("Sec", 0.0_f32))?;
        assert_eq!(sec, Some(0.2));
        graph.array("Items", read_clip)
    };
    let items = read_object(&file, "graph", read).unwrap();
    assert_eq!(items, [("a".to_owned(), 1.0), ("b".to_owned(), 0.5)]);
}

#[test]
fn the_first_wrong_value_ends_the_read_with_its_full_path() {
    let read = |graph: &Reader| -> Result<()> {
        graph.array("Items", read_clip)?;
        graph.object("Blend", |blend| blend.get::<f32>("Sec"))?;
        match graph.get::<i32>("Version")? {
            Some(1) | None => Ok(()),
            Some(_) => Err(graph.error("Version", "must be 1")),
        }
    };
    for (text, expected) in [
        ("[]", "graph must be an object"),
        (
            r#"{"Items": [{"Clip": "a"}, {"Clip": "b", "Wieght": 0.5}], "Blend": 1}"#,
            "graph.Items[1]: unknown key 'Wieght' (known: Clip, Weight)",
        ),
        (r#"{"Items": [{}]}"#, "graph.Items[0].Clip: is required"),
        (r#"{"Items": [1]}"#, "graph.Items[0] must be an object"),
        (r#"{"Items": 2}"#, "graph.Items: must be an array"),
        (r#"{"Blend": 2}"#, "graph.Blend: must be an object"),
        (
            r#"{"Blend": {"Sec": null}}"#,
            "graph.Blend.Sec: must be a finite number",
        ),
        (r#"{"Version": 2, "Typo": 1}"#, "graph.Version: must be 1"),
        (
            r#"{"Typo": 1}"#,
            "graph: unknown key 'Typo' (known: Items, Blend, Version)",
        ),
    ] {
        assert_eq!(message(read_object(&parse(text), "graph", read)), expected);
    }
    let nullable = read_object(&parse(r#"{"Typo": 1, "Sec": 1.0}"#), "graph", |graph| {
        graph.get_nullable::<f32>("Sec")
    });
    assert_eq!(
        message(nullable.map(|_| ())),
        "graph: unknown key 'Typo' (known: Sec)"
    );
    let foreign = parse(r#"{"Vendor": 1, "Blend": {"Extra": 1}}"#);
    read_object_allowing_unknown(&foreign, "graph", read).unwrap();
}
