use plana_cooker::app::{Options, parse_args};
use plana_core::error::Result;

use crate::assert_fails;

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

    let game = parse(&["--content", "games/demo/content"]).unwrap();
    assert_eq!(game.output, "games/demo/content/cooked");

    for (args, expected) in [
        (
            &["--input", "a.gltf", "--bogus"][..],
            "Unknown option: '--bogus'",
        ),
        (
            &["-i", "a.gltf", "--content", "content"],
            "--content <DIR> already names what is cooked",
        ),
        (&["--input"], "Missing value for '--input'"),
        (&["-i", "a.gltf", "--model-prefix"], "'--model-prefix'"),
        (&["--force"], "--content <DIR> is required"),
        (&[], "--content <DIR> is required"),
        (
            &["-i", "bin", "--package", "games/demo"],
            "--package needs --output",
        ),
    ] {
        assert_fails(parse(args), expected);
    }
}
