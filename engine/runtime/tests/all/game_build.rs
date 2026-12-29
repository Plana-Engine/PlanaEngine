//! Builds that run beside the engine, on a small program and game of their own.

use std::path::{Path, PathBuf};

use plana_runtime::game_build::{
    BuildOutcome, FinishedBuild, GameBuild, OutsideBuild, outside_library,
};
use tempfile::TempDir;

use crate::arena::wait_until;

const PACKAGES: [&str; 2] = ["tiny_program", "tiny_game"];

struct Workspace(TempDir);

impl Workspace {
    fn new() -> Self {
        let workspace = Self(tempfile::tempdir().unwrap());
        workspace.write(
            "Cargo.toml",
            "[workspace]\nresolver = \"3\"\nmembers = [\"tiny_program\", \"tiny_game\"]\n",
        );
        for package in PACKAGES {
            let manifest = format!("[package]\nname = \"{package}\"\nedition = \"2024\"\n");
            workspace.write(&format!("{package}/Cargo.toml"), &manifest);
        }
        workspace.write("tiny_program/src/main.rs", "fn main() {}\n");
        workspace.write_game("pub fn rule() -> u32 { 1 }\n");
        workspace
    }
    fn write(&self, path: &str, text: &str) {
        let path = self.0.path().join(path);
        std::fs::create_dir_all(path.parent().unwrap()).unwrap();
        std::fs::write(path, text).unwrap();
    }
    fn write_game(&self, text: &str) {
        self.write("tiny_game/src/lib.rs", text);
    }
    fn program(&self) -> PathBuf {
        let name = format!("tiny_program{}", std::env::consts::EXE_SUFFIX);
        self.0.path().join("target/debug").join(name)
    }
    fn build(&self, build: &mut GameBuild) -> FinishedBuild {
        build.start(self.0.path(), &PACKAGES).unwrap();
        wait_for_result(build)
    }
    /// Builds that begin when the program is there.
    fn start_program(&self) -> GameBuild {
        let first = self.build(&mut GameBuild::new(&self.program()));
        assert_eq!(first.outcome, BuildOutcome::EngineChanged, "{first:?}");
        GameBuild::new(&self.program())
    }
}

fn wait_for_result(build: &mut GameBuild) -> FinishedBuild {
    let mut finished = None;
    wait_until(|| {
        finished = build.take_result();
        finished.is_some()
    });
    assert_eq!(build.take_result(), None);
    finished.unwrap()
}

#[test]
fn a_build_tells_new_game_code_from_a_new_engine() {
    let workspace = Workspace::new();
    let mut build = workspace.start_program();
    workspace.write_game("pub fn rule() -> u32 { 22 }\n");
    let game_only = workspace.build(&mut build);
    assert_eq!(game_only.outcome, BuildOutcome::GameOnly);
    assert!(game_only.build_sec > 0.0 && game_only.output.contains("tiny_game"));

    workspace.write("tiny_program/src/main.rs", "fn main() { println!(); }\n");
    // The engine is linked, and then the game fails.
    workspace.write_game("pub fn rule() -> u32 { true }\n");
    let failed = workspace.build(&mut build);
    assert_eq!(failed.outcome, BuildOutcome::Failed);
    assert!(failed.output.contains("mismatched types"), "{failed:?}");
    workspace.write_game("pub fn rule() -> u32 { 333 }\n");
    let engine_too = workspace.build(&mut build);
    assert_eq!(engine_too.outcome, BuildOutcome::EngineChanged);
}

#[test]
fn a_cancelled_build_gives_no_result_and_the_next_one_does() {
    let workspace = Workspace::new();
    let mut build = workspace.start_program();
    workspace.write_game("pub fn rule() -> u32 { 22 }\n");
    build.start(workspace.0.path(), &PACKAGES).unwrap();
    build.cancel();
    assert!(!build.is_running());
    assert_eq!(build.take_result(), None);
    let next = workspace.build(&mut build);
    assert_eq!(next.outcome, BuildOutcome::GameOnly);
    assert!(Path::new(&workspace.program()).is_file());
}

/// A small engine in a checkout, and a game outside it.
struct Checkout(TempDir);

impl Checkout {
    fn new() -> Self {
        let checkout = Self(tempfile::tempdir().unwrap());
        for (path, text) in [
            (
                "engine/Cargo.toml",
                "[workspace]\nresolver = \"3\"\nmembers = [\"core\", \"dylib\"]\n",
            ),
            (
                "engine/.cargo/config.toml",
                "[build]\nrustflags = [\"-Cprefer-dynamic\"]\n",
            ),
            (
                "engine/core/Cargo.toml",
                "[package]\nname = \"plana_core\"\nedition = \"2024\"\n",
            ),
            (
                "engine/core/build.rs",
                "fn main() { println!(\"cargo::rustc-link-search={}\", std::env::var(\"OUT_DIR\").unwrap()); }\n",
            ),
            (
                "engine/dylib/Cargo.toml",
                "[package]\nname = \"plana_dylib\"\nedition = \"2024\"\n\
                 [lib]\ncrate-type = [\"dylib\"]\n\
                 [dependencies]\nplana_core = { path = \"../core\" }\n",
            ),
            ("engine/dylib/src/lib.rs", "pub extern crate plana_core;\n"),
            (
                "game/Cargo.toml",
                "[workspace]\n[package]\nname = \"star\"\nedition = \"2024\"\n\
                 [lib]\ncrate-type = [\"dylib\"]\n",
            ),
            (
                "game/src/lib.rs",
                "extern crate plana_dylib;\npub fn rule() -> u32 { plana_core::number() }\n",
            ),
        ] {
            checkout.write(path, text);
        }
        checkout.write_number("1");
        checkout.write_test("1");
        std::fs::create_dir_all(checkout.path("engine/samples")).unwrap();
        std::fs::create_dir_all(checkout.path("engine/target/debug")).unwrap();
        // Cargo fills it. It marks a checkout.
        checkout.write("engine/Cargo.lock", "version = 4\n");
        checkout
    }
    fn path(&self, path: &str) -> PathBuf {
        self.0.path().join(path)
    }
    fn write(&self, path: &str, text: &str) {
        let path = self.path(path);
        std::fs::create_dir_all(path.parent().unwrap()).unwrap();
        std::fs::write(path, text).unwrap();
    }
    /// The code of the engine.
    fn write_number(&self, value: &str) {
        let text = format!("pub fn number() -> u32 {{ {value} }}\n");
        self.write("engine/core/src/lib.rs", &text);
    }
    fn write_test(&self, expected: &str) {
        let text =
            format!("#[test]\nfn the_rule_holds() {{ assert_eq!(star::rule(), {expected}); }}\n");
        self.write("game/tests/rules.rs", &text);
    }
    /// What a program that starts now finds.
    fn build(&self, build: OutsideBuild) -> FinishedBuild {
        let mut cargo = GameBuild::new(&self.path("engine/target/debug/plana"));
        cargo.start_outside(&self.path("game"), build).unwrap();
        assert!(cargo.is_running());
        wait_for_result(&mut cargo)
    }
}

#[test]
fn a_game_outside_a_checkout_follows_the_engine_that_is_built_there() {
    let checkout = Checkout::new();
    let first = checkout.build(OutsideBuild::Making);
    assert_eq!(first.outcome, BuildOutcome::EngineChanged, "{first:?}");
    let library = outside_library(&checkout.path("game"), "star", OutsideBuild::Making);
    assert!(library.is_file());
    let again = checkout.build(OutsideBuild::Making);
    assert_eq!(again.outcome, BuildOutcome::GameOnly, "{again:?}");
    assert!(!again.output.contains("Compiling"), "{again:?}");

    let tested = checkout.build(OutsideBuild::Testing);
    assert_eq!(tested.outcome, BuildOutcome::GameOnly, "{tested:?}");
    assert!(
        tested.output.contains("the_rule_holds ... ok"),
        "{tested:?}"
    );

    // The game did not change, but what it is built against did.
    checkout.write_number("20 + 2");
    let changed = checkout.build(OutsideBuild::Making);
    assert_eq!(changed.outcome, BuildOutcome::EngineChanged, "{changed:?}");
    assert!(changed.output.contains("Compiling star"), "{changed:?}");
    let failed = checkout.build(OutsideBuild::Testing);
    assert_eq!(failed.outcome, BuildOutcome::Failed, "{failed:?}");
    assert!(
        failed.output.contains("the_rule_holds ... FAILED"),
        "{failed:?}"
    );
    checkout.write_test("22");
    let passed = checkout.build(OutsideBuild::Testing);
    assert_eq!(passed.outcome, BuildOutcome::GameOnly, "{passed:?}");
}

#[test]
fn a_game_outside_a_checkout_is_not_built_without_its_engine() {
    let checkout = Checkout::new();
    checkout.write_number("true");
    let broken = checkout.build(OutsideBuild::Making);
    assert_eq!(broken.outcome, BuildOutcome::Failed);
    assert!(broken.errors().contains("mismatched types"), "{broken:?}");
    assert!(!broken.output.contains("star"), "{broken:?}");

    checkout.write_number("1");
    checkout.write(
        "engine/Cargo.toml",
        "[workspace]\nresolver = \"3\"\nmembers = [\"core\"]\n",
    );
    let without = checkout.build(OutsideBuild::Shipping);
    assert_eq!(without.outcome, BuildOutcome::Failed);
    let reason = "error: cargo made no engine library";
    assert!(without.output.contains(reason), "{without:?}");
}
