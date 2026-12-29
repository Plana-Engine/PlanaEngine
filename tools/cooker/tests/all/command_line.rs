use clap::Parser as _;
use plana_cooker::app::Options;

#[test]
fn every_option_is_read_and_a_bad_one_is_named() {
    let full = Options::try_parse_from([
        "--input",
        "a.vmd",
        "-o",
        "out",
        "--prefix",
        "engine://motions/x",
        "--model",
        "m.gltf",
        "--model-prefix",
        "engine://models/m",
        "--force",
        "--json",
    ]);
    let expected = Options {
        input: Some("a.vmd".into()),
        output: Some("out".into()),
        prefix: Some("engine://motions/x".to_owned()),
        model: Some("m.gltf".into()),
        model_prefix: Some("engine://models/m".to_owned()),
        force: true,
        json: true,
        ..Options::default()
    };
    assert_eq!(full.unwrap(), expected);

    for (args, expected) in [
        (&["--input", "a.gltf", "--bogus"][..], "'--bogus'"),
        (
            &["-i", "a.gltf", "--content", "content"],
            "cannot be used with '--content <DIR>'",
        ),
        (&["--input"], "'--input <FILE|DIR>'"),
        (&["--force"], "--input <FILE|DIR>"),
        (
            &["-i", "bin", "--package", "samples/demo"],
            "--output <DIR>",
        ),
    ] {
        let error = Options::try_parse_from(args).unwrap_err().to_string();
        assert!(error.contains(expected), "'{error}' lacks '{expected}'");
    }
}
