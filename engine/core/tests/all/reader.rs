use plana_core::NamedEnum;
use plana_core::error::Result;
use plana_core::math::Vec4;
use plana_core::reader::{FromJson, JsonObjectReader, read_object, read_object_allowing_unknown};
use plana_core::reflect::Reflect;

use crate::{message, parse};

fn read_value<T: FromJson>(text: &str) -> Result<T> {
    let file = parse(&format!(r#"{{"Value": {text}}}"#));
    read_object(&file, "file", |file| file.required("Value"))
}

#[test]
fn values_are_read_in_the_type_asked_for() {
    assert_eq!(read_value::<f64>("2.5").unwrap(), 2.5);
    assert_eq!(read_value::<i32>("-7").unwrap(), -7);
    assert_eq!(read_value::<u64>("5000000000").unwrap(), 5_000_000_000);
    let color = Vec4::new(0.1, 0.2, 0.3, 1.0);
    assert_eq!(read_value::<Vec4>("[0.1, 0.2, 0.3, 1.0]").unwrap(), color);
    assert_eq!(read_value::<Vec<f32>>("[0.5, 1.5]").unwrap(), [0.5, 1.5]);
    assert_eq!(read_value::<Vec<i32>>("[-1, 2]").unwrap(), [-1, 2]);
    assert_eq!(read_value::<Vec<u32>>("[3, 4, 5]").unwrap(), [3, 4, 5]);
}

#[test]
fn wrong_types_and_numbers_out_of_range_are_refused() {
    assert_eq!(
        message(read_value::<Vec<u32>>("[1, -2]")),
        "file.Value: must be an array of integers from 0 to 4294967295"
    );
    assert_eq!(
        message(read_value::<i32>("3000000000")),
        "file.Value: must be an integer from -2147483648 to 2147483647"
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
    assert_eq!(read_value::<Gait>(r#""Run""#).unwrap(), Gait::Run);
    assert_eq!(
        message(read_value::<Gait>(r#""Count""#)),
        "file.Value: unknown value 'Count' (known: Walk, Run)"
    );
    assert_eq!(
        message(read_value::<Gait>("1")),
        "file.Value: must be a string"
    );
}

#[test]
fn an_object_of_any_keys_is_read_key_by_key() {
    let object = parse(r#"{"2": 0.5, "7": 1.0}"#);
    let weights = read_object(&object, "morph", |morph| {
        let weight = |key: &String| Ok((key.clone(), morph.required::<f32>(key)?));
        morph.keys().map(weight).collect::<Result<Vec<_>>>()
    });
    assert_eq!(
        weights.unwrap(),
        [("2".to_owned(), 0.5), ("7".to_owned(), 1.0)]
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

#[derive(Clone, Reflect)]
struct Step {
    #[field(required)]
    clip: String,
    #[field(default = 0.5, at_least = 0.0)]
    height_m: f32,
    #[field(transient)]
    played: bool,
}

#[test]
fn a_reflected_struct_takes_its_fields_from_the_keys_of_the_object() {
    let read = |text: &str| {
        read_object(&parse(text), "step", |step| {
            Ok((step.fields::<Step>()?, step.get_or("Side", 0)?))
        })
    };
    let (step, side) = read(r#"{"Clip": "up", "Side": 2}"#).unwrap();
    assert_eq!((step.clip.as_str(), step.height_m, side), ("up", 0.5, 2));
    assert!(!step.played);
    assert_eq!(
        read(r#"{"Clip": "up", "HeightM": 2}"#).unwrap().0.height_m,
        2.0
    );
    for (text, expected) in [
        ("{}", "step.Clip: is required"),
        (
            r#"{"Clip": "up", "HeightM": -1}"#,
            "step.HeightM: value -1 is out of range",
        ),
        (r#"{"Clip": 3}"#, "step.Clip: expected string"),
        (r#"{"Clip": "up", "Played": true}"#, "'Played'"),
    ] {
        let error = message(read(text));
        assert!(error.contains(expected), "{text}: {error}");
    }
}
