//! Making, opening and packaging a game from the Editor. The program of the Editor is a script, which Windows cannot
//! start.

use std::fs;
use std::os::unix::fs::PermissionsExt as _;
use std::path::Path;

use plana_editor::next_run::take_over_mark;
use plana_editor::{EditorOptions, ProgramStart, RunningEditor};

use crate::yard::Yard;

const SCRIPT: &str = r#"#!/bin/sh
echo "$*" >> "FOLDER/started.txt"
case "$*" in
    --new-game*bad*) echo "[ERROR][Cli] the name is bad" >&2; exit 1 ;;
    --new-game*) mkdir -p "$2"; echo '{"default_scene": "game://scenes/a.scene.json"}' > "$2/plana_project.json" ;;
    *--takes-over*) mkdir -p "$(dirname MARK)"; touch MARK_$$.up ;;
esac
"#;

fn yard() -> Yard {
    let mut yard = Yard::new();
    let folder = yard.folder.path().to_owned();
    let program = folder.join("editor.sh");
    let marks = take_over_mark(0, 0).parent().unwrap().to_owned();
    let mark = marks.join(std::process::id().to_string());
    let script = SCRIPT.replace("FOLDER", folder.to_str().unwrap());
    fs::write(&program, script.replace("MARK", mark.to_str().unwrap())).unwrap();
    fs::set_permissions(&program, fs::Permissions::from_mode(0o700)).unwrap();
    yard.editor.stop(&mut yard.commands);
    let options = EditorOptions {
        starts_paused: true,
        start: Some(ProgramStart {
            program,
            arguments: vec!["--game=old_game".to_owned()],
            ..ProgramStart::default()
        }),
        ..EditorOptions::default()
    };
    yard.editor = RunningEditor::start(&mut yard.commands, options).unwrap();
    yard.step(2);
    yard
}

fn ask_for(yard: &mut Yard, command: &str, folder: &Path) {
    yard.run_by_name(command);
    yard.answer(folder.to_str().unwrap());
}

fn has_line(yard: &Yard, text: &str) -> bool {
    let lines = yard.dialog().lines;
    lines.iter().any(|line| line.label.contains(text))
}

fn read_starts(yard: &Yard) -> Vec<String> {
    let text = fs::read_to_string(yard.folder.path().join("started.txt")).unwrap_or_default();
    text.lines().map(str::to_owned).collect()
}

fn opened(game: &Path) -> String {
    format!(
        "--game {} --scene game://scenes/a.scene.json --takes-over {}",
        game.display(),
        std::process::id()
    )
}

#[test]
fn a_new_game_takes_the_place_of_the_open_one() {
    let mut yard = yard();
    let bad = yard.folder.path().join("bad");
    ask_for(&mut yard, "new game", &bad);
    yard.wait_until(|yard| has_line(yard, "the name is bad"));
    assert!(!yard.is_closed());
    yard.click("dialog_cancel");

    let game = yard.folder.path().join("star");
    ask_for(&mut yard, "new game", &game);
    yard.wait_until(|yard| read_starts(yard).len() == 3 && !yard.shows("dialog_box"));
    assert!(yard.is_closed());
    let starts = read_starts(&yard);
    assert_eq!(starts[1], format!("--new-game {}", game.display()));
    assert_eq!(starts[2], opened(&game));
}

#[test]
fn a_folder_without_a_game_does_not_open() {
    let mut yard = yard();
    let folder = yard.folder.path().to_owned();
    ask_for(&mut yard, "open game folder", &folder);
    assert!(has_line(&yard, "has no plana_project.json"));
    assert_eq!(read_starts(&yard), Vec::<String>::new());
}

#[test]
fn the_open_game_is_packaged() {
    let mut yard = yard();
    let package = yard.folder.path().join("package");
    ask_for(&mut yard, "package game", &package);
    yard.wait_until(|yard| !yard.shows("dialog_box"));
    assert!(!yard.is_closed());
    let expected = format!("--game old_game --package {}", package.display());
    assert_eq!(read_starts(&yard), [expected]);
}
