//! Cargo builds a library again for every other set of features.

use std::collections::BTreeSet;
use std::process::Command;

fn libraries(arguments: &[&str]) -> BTreeSet<String> {
    let output = Command::new(env!("CARGO"))
        .args([
            "tree", "--locked", "--prefix", "none", "--format", "{p} {f}",
        ])
        .args(arguments)
        .current_dir(env!("CARGO_MANIFEST_DIR"))
        .output()
        .expect("cargo starts");
    assert!(
        output.status.success(),
        "{}",
        String::from_utf8_lossy(&output.stderr)
    );
    String::from_utf8_lossy(&output.stdout)
        .lines()
        .map(|line| line.trim_end_matches(" (*)").to_owned())
        .collect()
}

#[test]
fn tests_use_the_engine_that_cargo_build_makes() {
    let for_tests = libraries(&["--workspace"]);
    let for_play = libraries(&["--workspace", "--edges", "normal,build"]);
    let only_for_play: Vec<_> = for_play.difference(&for_tests).collect();
    assert!(
        only_for_play.is_empty(),
        "a [dev-dependencies] entry turns on more features of these libraries, so that tests build the engine a second \
         time; give the entry the same features as elsewhere, or turn them on for every build: {only_for_play:#?}"
    );
}
