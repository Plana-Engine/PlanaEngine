//! The program with the Editor.

use std::path::Path;
use std::process::{Command, Stdio};

use clap::{CommandFactory as _, Parser as _};
use plana_agent::launch::FrameRun;
use plana_cli::options::DevelopmentOptions;
use plana_editor::next_run::take_over_mark;
use plana_runtime::config::GameQuit;
use tempfile::TempDir;

use crate::{config, parse};

#[test]
fn the_editor_has_a_window_and_runs_until_it_is_closed() {
    assert!(config("--editor").has_window());
    assert!(config("--editor --frames 3").has_window());
    assert!(config("--editor --mcp").has_window());
    assert_eq!(parse("--editor").frame_run(), FrameRun::UntilQuit);
}

#[test]
fn a_game_that_quits_ends_its_play_and_not_the_editor() {
    assert_eq!(config("--editor").game_quit, GameQuit::Play);
    assert_eq!(config("").game_quit, GameQuit::Program);
}

/// Whoever started it waits for its end, so a crash must not start another.
#[test]
fn a_run_that_was_asked_for_something_ends_by_itself() {
    assert!(!parse("--editor").ends_by_itself());
    assert!(!parse("--editor --agent-port 0 --frames 0").ends_by_itself());
    assert!(parse("--editor --frames 3").ends_by_itself());
    assert!(parse("--editor --rpc {}").ends_by_itself());
    assert!(parse("--editor --mcp").ends_by_itself());
}

#[test]
fn help_leaves_out_what_only_an_editor_gives_to_the_next() {
    let help = DevelopmentOptions::command().render_long_help().to_string();
    assert!(help.contains("--editor"));
    for hidden in [
        "--ai-chat-dir",
        "--after-crash",
        "--after-restart",
        "--takes-over",
    ] {
        assert!(!help.contains(hidden), "{hidden}");
        let without_editor = ["plana", hidden, "1"];
        assert!(DevelopmentOptions::try_parse_from(without_editor).is_err());
    }
}

#[test]
fn an_editor_takes_the_place_of_the_one_before_it() {
    let folder = TempDir::new().unwrap();
    let mut before = Command::new(env!("CARGO_BIN_EXE_plana"));
    let mut before = before.arg("--help").stdout(Stdio::null()).spawn().unwrap();
    before.wait().unwrap();
    let mark = take_over_mark(before.id());

    let content = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../content");
    let mut editor = Command::new(env!("CARGO_BIN_EXE_plana"));
    // Without a screen and without pictures.
    editor.env("SDL_VIDEODRIVER", "dummy");
    editor.env("PLANA_SLANG_DIR", folder.path());
    editor.args(["--editor", "--frames", "5"]);
    editor.arg("--content-root").arg(content);
    editor.arg("--save-dir").arg(folder.path());
    editor.arg("--ai-chat-dir").arg(folder.path().join("chat"));
    editor.args(["--takes-over", &before.id().to_string()]);
    let done = editor.output().unwrap();
    std::fs::remove_file(mark).expect("the Editor before it is told to close");
    if done.status.success() {
        assert!(folder.path().join("chat").is_dir());
    } else {
        let told = String::from_utf8_lossy(&done.stderr);
        assert!(told.contains("the Editor needs a graphics card"), "{told}");
    }
}

/// Else the first rebuild of a game after `cargo test --workspace` compiles the whole engine again. On Windows it
/// still does: the launcher's window needs more of the `windows` crate than the engine.
#[test]
#[cfg(target_os = "linux")]
fn a_rebuild_uses_the_crates_that_the_workspace_built() {
    use std::collections::BTreeSet;

    let crates_with_features = |packages: &[&str]| -> BTreeSet<String> {
        let mut tree = Command::new(env!("CARGO"));
        tree.current_dir(env!("CARGO_MANIFEST_DIR"));
        tree.args(["tree", "--locked", "--offline", "--edges=no-dev"]);
        tree.args(["--prefix=none", "--no-dedupe", "--format={p} {f}"]);
        let tree = tree.args(packages).output().unwrap();
        assert!(tree.status.success(), "{tree:?}");
        let lines = String::from_utf8(tree.stdout).unwrap();
        lines.lines().map(str::to_owned).collect()
    };
    let of_workspace = crates_with_features(&["--workspace"]);
    let rebuilt = ["-pplana", "-pplana_cooker", "-phorror_sample"];
    let of_rebuild = crates_with_features(&rebuilt);
    let others: Vec<_> = of_rebuild.difference(&of_workspace).collect();
    assert!(others.is_empty(), "{others:#?}");
}

/// The box with the reason has no screen here, but the reason is in the log of the crash too.
#[test]
fn an_editor_that_cannot_start_again_ends() {
    let mut editor = Command::new(env!("CARGO_BIN_EXE_plana"));
    editor.env("SDL_VIDEODRIVER", "dummy");
    editor.args(["--editor", "--game", "no_such_game", "--after-crash", "1"]);
    let done = editor.output().unwrap();
    assert_eq!(done.status.code(), Some(2));
    let told = String::from_utf8_lossy(&done.stderr);
    assert!(told.contains("no_such_game"), "{told}");
}
