use std::path::Path;

use plana_core::json::Json;
use plana_core::json_object;

use crate::{message, parse};

#[test]
fn canonical_text_is_stable_and_one_value_a_line() {
    let value = json_object! {
        "Zeta": 1,
        "Components": json_object! { "Transform": json_object! {
            "Scale": vec![1_f32, 1.0, 1.0],
            "Position": Json::Array(vec![Json::from(0.1_f32), Json::from(2.0), Json::from(-3.5)]),
        }},
        "Alpha": "가나다 \"quoted\"",
        "EmptyObject": Json::object(),
        "Flag": true,
        "Nothing": Json::Null,
        "Tiny": 2.5e-7,
        "Big": 1.0e20,
        "DoubleOnly": 0.1,
        "List": vec![json_object! { "B": 2, "A": 1 }],
    };
    let expected = r#"{
  "Alpha": "가나다 \"quoted\"",
  "Big": 1.0e20,
  "DoubleOnly": 0.1,
  "EmptyObject": {},
  "Flag": true,
  "Nothing": null,
  "Tiny": 2.5e-7,
  "Zeta": 1,
  "Components": {
    "Transform": {
      "Position": [0.1, 2.0, -3.5],
      "Scale": [1.0, 1.0, 1.0]
    }
  },
  "List": [
    {
      "A": 1,
      "B": 2
    }
  ]
}
"#;
    assert_eq!(value.to_canonical_text(), expected);
    assert_eq!(parse(expected).to_canonical_text(), expected);
}

#[test]
fn the_keys_that_say_what_an_object_is_come_first() {
    let header = parse(r#"{"Entities": [], "Name": {"X": 1}, "SchemaVersion": 5, "A": 1}"#);
    let expected = "{\n  \"SchemaVersion\": 5,\n  \"Name\": {\n    \"X\": 1\n  },\n  \"A\": 1,\n  \"Entities\": []\n}\n";
    assert_eq!(header.to_canonical_text(), expected);
}

fn check_folder(folder: &Path, not_canonical: &mut Vec<String>, count: &mut usize) {
    for entry in std::fs::read_dir(folder).into_iter().flatten().flatten() {
        let path = entry.path();
        let name = entry.file_name().into_string().unwrap_or_default();
        if path.is_dir() && !["local", "external", "cooked", "source"].contains(&&*name) {
            check_folder(&path, not_canonical, count);
        } else if name.ends_with(".json") && path.is_file() {
            *count += 1;
            let text = std::fs::read(&path).unwrap();
            if Json::parse(&text)
                .ok()
                .map(|json| json.to_canonical_text().into_bytes())
                != Some(text)
            {
                not_canonical.push(path.display().to_string());
            }
        }
    }
}

#[test]
fn committed_content_files_are_canonical() {
    let mut not_canonical = Vec::new();
    let mut count = 0;
    let root = Path::new(env!("CARGO_MANIFEST_DIR")).join("../..");
    check_folder(&root.join("engine/content"), &mut not_canonical, &mut count);
    for game in std::fs::read_dir(root.join("games")).unwrap().flatten() {
        check_folder(&game.path().join("content"), &mut not_canonical, &mut count);
    }
    assert!(count > 300, "only {count} files");
    assert_eq!(not_canonical, Vec::<String>::new());
}

#[test]
fn compact_text_is_one_line() {
    assert_eq!(
        parse(r#"{"Id": 1, "Ok": true}"#).to_compact_text(),
        r#"{"Id":1,"Ok":true}"#
    );
    assert_eq!(
        parse(r#"{"B": 1, "A": [1.5, "x", null, false]}"#).to_compact_text(),
        r#"{"A":[1.5,"x",null,false],"B":1}"#
    );
    assert_eq!(Json::from(f64::NAN).to_compact_text(), "null");
    assert_eq!(
        parse("[-0.0, 100.0, 0.00002, 2.5e-7, -1e20]").to_compact_text(),
        "[-0.0,100.0,0.00002,2.5e-7,-1.0e20]"
    );
    assert_eq!(parse("[-0.0]").to_canonical_text(), "[0.0]\n");
    assert_eq!(Json::from("tab\there").to_compact_text(), r#""tab\there""#);
}

#[test]
fn comments_are_skipped_but_not_inside_strings() {
    let parsed = parse(
        "{ /* asset */ \"Path\": \"engine://textures/stone\", \"Pattern\": \"a/*b*/c\" // literal\n}",
    );
    assert_eq!(parsed.str_or("Path", ""), "engine://textures/stone");
    assert_eq!(parsed.str_or("Pattern", ""), "a/*b*/c");
}

#[test]
fn readers_check_the_type() {
    let value = parse(
        r#"{"Flag": true, "Small": 7, "Negative": -3, "Big": 18446744073709551615, "Float": 2.5, "Huge": 1e300,
            "Text": "hi", "List": [1, 2]}"#,
    );
    let get = |key: &str| &value[key];
    assert_eq!(get("Flag").as_bool(), Some(true));
    assert_eq!(get("Small").as_bool(), None);
    assert_eq!(
        (
            get("Small").as_i32(),
            get("Small").as_u32(),
            get("Small").as_f32()
        ),
        (Some(7), Some(7), Some(7.0))
    );
    assert_eq!(
        (get("Negative").as_i64(), get("Negative").as_u64()),
        (Some(-3), None)
    );
    assert_eq!(
        (get("Big").as_u64(), get("Big").as_i64()),
        (Some(u64::MAX), None)
    );
    assert_eq!(
        (get("Float").as_f64(), get("Float").as_i64()),
        (Some(2.5), None)
    );
    assert!(get("Huge").as_f64().is_some() && get("Huge").as_f32().is_none());
    assert_eq!(get("List")[1].as_i32(), Some(2));
    assert!(
        get("List")[2].is_null() && get("Missing").is_null() && get("Text").elements().is_empty()
    );
    assert_eq!(value.str_or("Small", "none"), "none");
}

#[test]
fn numbers_compare_by_value() {
    assert_eq!(Json::from(1), Json::from(1.0));
    assert_eq!(Json::from(1), Json::from(1_u64));
    assert_ne!(Json::from(-1), Json::from(u64::MAX));
    assert_ne!(Json::from(true), Json::from(1));
    assert_eq!(Json::from(0.01_f32), Json::from(0.01));
}

#[test]
fn a_key_given_twice_in_one_object_is_an_error_at_the_second() {
    let twice = message(Json::parse(b"{\n  \"K\": 1,\n  \"\\u004b\": 2\n}"));
    assert_eq!(
        twice,
        "parse error at line 3, column 3: the object already has a member with this key"
    );
    assert!(Json::parse(br#"{"K": {"K": 1}, "L": [{"K": 1}, {"K": 2}]}"#).is_ok());
}

#[test]
fn a_parse_error_names_line_and_column() {
    assert!(message(Json::parse(b"{\n  \"A\": }")).starts_with("parse error at line 2, column 8"));
    for bad in ["[1] trailing", "", "{"] {
        assert!(Json::parse(bad.as_bytes()).is_err(), "{bad}");
    }
}

#[test]
fn an_f32_keeps_its_value_as_its_shortest_decimal() {
    for bits in (1..0x7F80_0000_u32).step_by(104_729) {
        let number = f32::from_bits(bits);
        assert_eq!(Json::from(number).as_f32(), Some(number));
    }
    for position in [1_234_567.125, 131_072.062_5, 65_536.031_25] {
        let text = json_object! { "X": position }.to_canonical_text();
        assert_eq!(parse(&text)["X"].as_f64(), Some(position));
    }
}

#[test]
fn values_are_built_changed_and_erased() {
    let mut built = Json::Null;
    built["A"].set("B", 1);
    assert_eq!(built, json_object! { "A": json_object! { "B": 1 } });
    built.remove("Other");
    built.remove("A");
    assert!(built.is_object() && built.is_empty());
    let mut list = Json::Null;
    list.push(1);
    list.push("two");
    list.remove("A");
    assert_eq!(list, parse(r#"[1, "two"]"#));
    list[0] = Json::from("one");
    assert_eq!(list[0].as_str(), Some("one"));
    assert_ne!(parse("[1, 2]"), parse("[1, 3]"));
    assert_ne!(parse(r#"{"A": 1}"#), parse(r#"{"B": 1}"#));
}

#[test]
fn text_nested_so_deep_that_visiting_it_would_use_up_the_stack_is_refused() {
    let nested = |levels| [vec![b'['; levels], vec![b']'; levels]].concat();
    assert!(Json::parse(&nested(256)).is_ok());
    assert!(message(Json::parse(&nested(257))).contains("256 levels"));
    assert!(message(Json::parse(&nested(300_000))).contains("256 levels"));
}

#[test]
fn a_number_that_no_file_can_hold_is_found_with_its_place() {
    let mut json = parse(r#"{"A": [1.0, {"B": 2.0}], "C": 3.0}"#);
    assert_eq!(json.find_not_finite(), None);
    json["A"][1]["B"] = Json::from(f64::NAN);
    assert_eq!(json.find_not_finite().as_deref(), Some("A[1].B"));
    json["A"][0] = Json::from(f32::INFINITY);
    assert_eq!(json.find_not_finite().as_deref(), Some("A[0]"));
}
