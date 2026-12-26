use std::path::Path;

use plana_ecs::json::Json;
use plana_ecs::json_object;

use crate::{message, parse};

#[test]
fn canonical_text_is_stable_and_one_value_a_line() {
    let value = json_object! {
        "zeta": 1,
        "components": json_object! { "Transform": json_object! {
            "scale": vec![1_f32, 1.0, 1.0],
            "position": Json::Array(vec![Json::from(0.1_f32), Json::from(2.0), Json::from(-3.5)]),
        }},
        "alpha": "가나다 \"quoted\"",
        "empty_object": Json::object(),
        "flag": true,
        "nothing": Json::Null,
        "tiny": 2.5e-7,
        "big": 1.0e20,
        "double_only": 0.1,
        "list": vec![json_object! { "b": 2, "a": 1 }],
    };
    let expected = r#"{
  "alpha": "가나다 \"quoted\"",
  "big": 1.0e20,
  "double_only": 0.1,
  "empty_object": {},
  "flag": true,
  "nothing": null,
  "tiny": 2.5e-7,
  "zeta": 1,
  "components": {
    "Transform": {
      "position": [0.1, 2.0, -3.5],
      "scale": [1.0, 1.0, 1.0]
    }
  },
  "list": [
    {
      "a": 1,
      "b": 2
    }
  ]
}
"#;
    assert_eq!(value.to_canonical_text(), expected);
    assert_eq!(parse(expected).to_canonical_text(), expected);
}

#[test]
fn the_keys_that_say_what_an_object_is_come_first() {
    let header = parse(r#"{"entities": [], "name": {"x": 1}, "schema_version": 5, "a": 1}"#);
    let expected =
        "{\n  \"schema_version\": 5,\n  \"name\": {\n    \"x\": 1\n  },\n  \"a\": 1,\n  \"entities\": []\n}\n";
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
            if Json::parse(&text).ok().map(|json| json.to_canonical_text().into_bytes()) != Some(text) {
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
    check_folder(&root.join("content"), &mut not_canonical, &mut count);
    for game in std::fs::read_dir(root.join("games")).unwrap().flatten() {
        check_folder(&game.path().join("content"), &mut not_canonical, &mut count);
    }
    assert!(count > 300, "only {count} files");
    assert_eq!(not_canonical, Vec::<String>::new());
}

#[test]
fn compact_text_is_one_line() {
    assert_eq!(parse(r#"{"id": 1, "ok": true}"#).to_compact_text(), r#"{"id":1,"ok":true}"#);
    assert_eq!(
        parse(r#"{"b": 1, "a": [1.5, "x", null, false]}"#).to_compact_text(),
        r#"{"a":[1.5,"x",null,false],"b":1}"#
    );
    assert_eq!(Json::from(f64::NAN).to_compact_text(), "null");
    assert_eq!(Json::from("tab\there").to_compact_text(), r#""tab\there""#);
}

#[test]
fn comments_are_skipped_but_not_inside_strings() {
    let parsed = parse("{ /* asset */ \"path\": \"engine://textures/stone\", \"pattern\": \"a/*b*/c\" // literal\n}");
    assert_eq!(parsed.str_or("path", ""), "engine://textures/stone");
    assert_eq!(parsed.str_or("pattern", ""), "a/*b*/c");
}

#[test]
fn readers_check_the_type() {
    let value = parse(
        r#"{"flag": true, "small": 7, "negative": -3, "big": 18446744073709551615, "float": 2.5, "huge": 1e300,
            "text": "hi", "list": [1, 2]}"#,
    );
    let get = |key| value.get(key);
    assert_eq!(get("flag").as_bool(), Some(true));
    assert_eq!(get("small").as_bool(), None);
    assert_eq!((get("small").as_i32(), get("small").as_u32(), get("small").as_f32()), (Some(7), Some(7), Some(7.0)));
    assert_eq!((get("negative").as_i64(), get("negative").as_u64()), (Some(-3), None));
    assert_eq!((get("big").as_u64(), get("big").as_i64()), (Some(u64::MAX), None));
    assert_eq!((get("float").as_f64(), get("float").as_i64()), (Some(2.5), None));
    assert!(get("huge").as_f64().is_some() && get("huge").as_f32().is_none());
    assert_eq!(get("list").at(1).as_i32(), Some(2));
    assert!(get("list").at(2).is_null() && get("missing").is_null() && get("text").elements().is_empty());
    assert_eq!(value.str_or("small", "none"), "none");
}

#[test]
fn numbers_compare_by_value() {
    assert_eq!(Json::from(1), Json::from(1.0));
    assert_eq!(Json::from(1), Json::from(1_u64));
    assert_ne!(Json::from(-1), Json::from(u64::MAX));
    assert_ne!(Json::from(true), Json::from(1));
    assert_eq!(Json::from(0.01_f32), Json::from(0.01));
    assert_eq!(parse(r#"{"k": 1, "k": 2}"#).get("k").as_i32(), Some(2));
}

#[test]
fn a_parse_error_names_line_and_column() {
    assert!(message(Json::parse(b"{\n  \"a\": }")).starts_with("parse error at line 2, column 8"));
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
        let text = json_object! { "x": position }.to_canonical_text();
        assert_eq!(parse(&text).get("x").as_f64(), Some(position));
    }
}
