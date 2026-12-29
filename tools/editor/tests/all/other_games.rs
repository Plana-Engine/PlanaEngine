use std::fs;
use std::path::Path;

use plana_core::json::Json;
use plana_core::json_object;
use plana_editor::dialogs::LoadScene;
use plana_editor::other_games::{GameScene, list_scenes_of_other_games};
use plana_editor::{EditorOptions, ProgramStart, RunningEditor};
use plana_runtime::game_library::library_file_name;

use crate::yard::Yard;

const MILL: &str = "game://scenes/mill.scene.json";

fn add_game(games: &Path, name: &str, scenes: &[&str]) {
    let folder = games.join(name).join("content/scenes");
    fs::create_dir_all(&folder).unwrap();
    let scene = json_object! {
        "schema_version": 5, "required_game_module": name, "entities": Json::array(),
    };
    for file in scenes {
        fs::create_dir_all(folder.join(file).parent().unwrap()).unwrap();
        fs::write(folder.join(file), scene.to_canonical_text()).unwrap();
    }
}

fn has_line(yard: &Yard, text: &str) -> bool {
    yard.dialog()
        .lines
        .iter()
        .any(|line| line.label.contains(text))
}

/// The yard beside a game "mill" whose library `is_built`. The Editor starts itself as `editor.sh`.
fn yard_beside_mill(is_built: bool) -> Yard {
    let mut yard = Yard::new();
    let folder = yard.folder.path().to_owned();
    let games = folder.join("samples");
    add_game(&games, "mill", &["mill.scene.json"]);
    if is_built {
        fs::write(folder.join(library_file_name("mill")), "built").unwrap();
    }
    yard.editor.stop(&mut yard.commands);
    let options = EditorOptions {
        starts_paused: true,
        start: Some(ProgramStart {
            program: folder.join("editor.sh"),
            samples_folder: Some(games),
            ..ProgramStart::default()
        }),
        ..EditorOptions::default()
    };
    yard.editor = RunningEditor::start(&mut yard.commands, options).unwrap();
    yard.step(2);
    yard
}

fn pick_mill(yard: &mut Yard) {
    let mut editor = yard.editor.borrow_mut();
    editor.act(&mut yard.commands, |cx, _| cx.open_dialog(LoadScene));
    drop(editor);
    yard.step(2);
    yard.click("dialog_field");
    yard.type_text("mill");
    assert_eq!(
        yard.dialog().tiles.last().unwrap().path,
        format!("mill: {MILL}")
    );
    yard.click("dialog_confirm");
    yard.step(1);
}

#[test]
fn the_scenes_of_the_other_games_are_listed_by_game() {
    let folder = tempfile::tempdir().unwrap();
    add_game(
        folder.path(),
        "mill",
        &["b.scene.json", "a/c.scene.json", "notes.json"],
    );
    add_game(folder.path(), "barn", &["d.scene.json"]);
    add_game(folder.path(), "open", &["e.scene.json"]);
    fs::write(folder.path().join("README.md"), "no game").unwrap();
    let scene = |game: &str, path: &str| GameScene {
        game: game.to_owned(),
        path: path.to_owned(),
    };
    assert_eq!(
        list_scenes_of_other_games(folder.path(), Some("open")),
        [
            scene("barn", "game://scenes/d.scene.json"),
            scene("mill", "game://scenes/a/c.scene.json"),
            scene("mill", "game://scenes/b.scene.json"),
        ]
    );
}

#[test]
fn a_scene_of_a_game_that_is_not_there_or_not_built_does_not_open() {
    let mut yard = yard_beside_mill(false);
    pick_mill(&mut yard);
    assert_eq!(yard.dialog().title, "Open scene in its game");
    assert!(has_line(&yard, "is not built yet"));
    assert!(!yard.shows("dialog_confirm"));
    yard.click("dialog_cancel");

    // A scene of this game's folder can name another game too.
    let lost = json_object! {
        "schema_version": 5, "required_game_module": "harbor", "entities": Json::array(),
    };
    fs::write(
        yard.file("game://scenes/lost.scene.json"),
        lost.to_canonical_text(),
    )
    .unwrap();
    let mut editor = yard.editor.borrow_mut();
    editor.act(&mut yard.commands, |cx, _| {
        cx.pick_scene("game://scenes/lost.scene.json");
    });
    drop(editor);
    yard.step(2);
    assert!(has_line(&yard, "there is no game 'harbor'"));
    assert!(!yard.shows("dialog_confirm"));
}

/// The Editor is a script, which Windows cannot start.
#[cfg(unix)]
mod launches {
    use std::fs;
    use std::os::unix::fs::PermissionsExt as _;

    use plana_core::json_object;
    use plana_editor::next_run::take_over_mark;

    use super::{MILL, has_line, pick_mill, yard_beside_mill};
    use crate::yard::POST;

    #[test]
    fn the_editor_ends_once_the_one_with_the_other_game_is_up() {
        let mut yard = yard_beside_mill(true);
        let folder = yard.folder.path().to_owned();
        let script = folder.join("editor.sh");
        let works = folder.join("works");
        let started = folder.join("started.txt");
        let mark = take_over_mark(std::process::id());
        fs::create_dir_all(mark.parent().unwrap()).unwrap();
        let text = format!(
            "#!/bin/sh\necho \"$*\" >> '{}'\ntest -f '{}' && touch '{}'\n",
            started.display(),
            works.display(),
            mark.display()
        );
        fs::write(&script, text).unwrap();
        fs::set_permissions(&script, fs::Permissions::from_mode(0o700)).unwrap();

        yard.select(&[POST]);
        yard.run(
            "entity_patch",
            json_object! { "uuid": POST, "name": "gate" },
        );
        pick_mill(&mut yard);
        assert!(has_line(&yard, "reopen in mill"));
        yard.click("dialog_confirm");
        // The unsaved name first.
        assert_eq!(yard.dialog().title, "Save changes?");
        assert!(!started.exists());
        yard.click("dialog_discard");
        yard.wait_until(|yard| has_line(yard, "stopped before it opened"));
        assert!(!yard.is_closed());

        fs::write(&works, "").unwrap();
        yard.click("dialog_confirm");
        yard.click("dialog_discard");
        yard.wait_until(|yard| !yard.shows("dialog_box"));
        assert!(yard.is_closed());
        let started = fs::read_to_string(started).unwrap();
        let expected = format!(
            "--game mill --scene {MILL} --takes-over {}",
            std::process::id()
        );
        assert_eq!(started.lines().collect::<Vec<_>>(), [&expected; 2]);
    }
}
