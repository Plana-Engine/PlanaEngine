//! Builds that run beside the engine, on a small program and game of their own.

use std::path::{Path, PathBuf};

use plana_runtime::game_build::{BuildOutcome, FinishedBuild, GameBuild};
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
        let mut finished = None;
        wait_until(|| {
            finished = build.take_result();
            finished.is_some()
        });
        assert_eq!(build.take_result(), None);
        finished.unwrap()
    }
    /// Builds that begin when the program is there.
    fn start_program(&self) -> GameBuild {
        let first = self.build(&mut GameBuild::new(&self.program()));
        assert_eq!(first.outcome, BuildOutcome::EngineChanged, "{first:?}");
        GameBuild::new(&self.program())
    }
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
