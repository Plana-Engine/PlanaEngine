use std::fs;

use plana_cooker::app::{Options, parse_args};
use plana_core::error::Result;

use crate::errors::{RED_TEXEL_TGA, Triangle};
use crate::{ContentFolder, assert_fails, run_cooker};

fn parse(args: &[&str]) -> Result<Options> {
    parse_args(&args.iter().map(|&arg| arg.to_owned()).collect::<Vec<_>>())
}

#[test]
fn every_option_is_read_and_a_bad_one_is_named() {
    let full = parse(&[
        "--input",
        "models",
        "-o",
        "out",
        "--prefix",
        "engine://models/x",
        "--model",
        "m.gltf",
        "--model-prefix",
        "engine://models/m",
        "--force",
        "--json",
    ]);
    let expected = Options {
        input: "models".to_owned(),
        output: "out".to_owned(),
        prefix: "engine://models/x".to_owned(),
        model: Some("m.gltf".to_owned()),
        model_prefix: "engine://models/m".to_owned(),
        force: true,
        print_json: true,
        ..Options::default()
    };
    assert_eq!(full.unwrap(), expected);

    let short = parse(&["-i", "a.gltf"]).unwrap();
    assert_eq!(short.input, "a.gltf");
    assert_eq!(short.output, "content/cooked");
    let help = parse(&["--json", "-h", "--bogus"]).unwrap();
    assert!(help.show_help && help.print_json);

    for (args, expected) in [
        (
            &["--input", "a.gltf", "--bogus"][..],
            "Unknown option: '--bogus'",
        ),
        (&["--input"], "Missing value for '--input'"),
        (&["-i", "a.gltf", "--model-prefix"], "'--model-prefix'"),
        (&["--force"], "--input <FILE|DIR> is required"),
        (&[], "--input <FILE|DIR> is required"),
        (
            &["-i", "bin", "--package", "demo"],
            "--package needs --game-source",
        ),
        (
            &["-i", "bin", "--package", "demo", "--game-source", "demo"],
            "--package needs --output",
        ),
    ] {
        assert_fails(parse(args), expected);
    }
}

/// So that a build cooks again when one of them changes.
#[test]
fn a_cook_with_a_stamp_names_every_file_it_read() {
    let folder = ContentFolder::new();
    let path_text = |name: &str| folder.path(name).to_str().unwrap().replace('\\', "/");
    let cook_and_read_rule = |file: &str| {
        let stamp = path_text("stamps/cook.stamp");
        let args = [
            "--input",
            &path_text(&format!("my models/{file}")),
            "--output",
            &path_text("cooked"),
            "--prefix",
            "game://cooked_file",
            "--stamp",
            &stamp,
        ];
        assert_eq!(run_cooker(&args), 0);
        assert!(folder.path("stamps/cook.stamp").is_file());
        let rule = fs::read_to_string(folder.path("stamps/cook.stamp.d")).unwrap();
        assert!(rule.starts_with(&(stamp + ":")));
        rule
    };

    folder.write("my models/paint #1.tga", RED_TEXEL_TGA);
    folder.write("my models/ramp.tga", RED_TEXEL_TGA);
    Triangle {
        primitives: r#"[{"attributes": {"POSITION": 0}, "indices": 1, "material": 0}]"#,
        more: r#""textures": [{"source": 0}], "images": [{"uri": "paint%20%231.tga"}],
            "materials": [{"name": "Paint", "pbrMetallicRoughness": {"baseColorTexture": {"index": 0}}}],"#,
        ..Triangle::default()
    }
    .write(&folder, "my models");
    folder.write(
        "my models/triangle.gltf.cook.json",
        r#"{"Materials": [{"Match": "Paint", "Ramp": "ramp.tga"}]}"#,
    );
    let rule = cook_and_read_rule("triangle.gltf");
    for file in [
        "triangle.gltf",
        "triangle.bin",
        "paint\\ \\#1.tga",
        "triangle.gltf.cook.json",
        "ramp.tga",
    ] {
        assert!(rule.contains(&format!("/my\\ models/{file}")), "{file}");
    }

    for (name, text) in [
        ("base", r#"{"Roughness": 0.5}"#),
        ("middle", r#"{"Parent": "base.material.json"}"#),
        ("child", r#"{"Parent": "middle.material.json"}"#),
    ] {
        folder.write(&format!("my models/{name}.material.json"), text);
    }
    let rule = cook_and_read_rule("child.material.json");
    assert!(rule.contains("/my\\ models/middle.material.json"));
    assert!(rule.contains("/my\\ models/base.material.json"));
}
