use std::fs;

use plana_editor::keymap::Keymap;
use plana_editor::preferences::Preferences;
use plana_editor::shortcuts::{KeyChord, SHORTCUTS, ShortcutCommand, find_shortcut};
use plana_platform::input::KeyCode;

use crate::yard::Yard;

fn row_of(name: &str) -> usize {
    find_shortcut(name).unwrap_or_else(|| panic!("no shortcut {name}"))
}
fn parse(label: &str) -> KeyChord {
    KeyChord::parse(label).unwrap_or_else(|| panic!("{label} is no key"))
}

#[test]
fn every_key_is_one_its_shortcut_may_have_and_reads_back_from_its_text() {
    for shortcut in SHORTCUTS {
        let chord = shortcut.first_chord;
        assert_eq!(shortcut.refuses(Some(chord)), None, "{}", shortcut.name);
        assert_eq!(KeyChord::parse(&chord.to_string()), Some(chord));
    }
    let all_held = KeyChord {
        ctrl: true,
        shift: true,
        alt: true,
        ..KeyChord::new(KeyCode::LeftBracket)
    };
    assert_eq!(KeyChord::parse("Ctrl+Shift+Alt+["), Some(all_held));
    for wrong in ["", "Ctrl+", "MouseLeft", "LeftShift"] {
        assert_eq!(KeyChord::parse(wrong), None, "{wrong}");
    }
}

#[test]
fn a_key_belongs_to_one_shortcut_at_most() {
    let mut keys = Keymap::default();
    let (save, undo) = (row_of("save_scene"), row_of("undo"));
    let undo_key = keys.chord(undo);
    assert_eq!(keys.set_chord(save, undo_key), Ok(Some(undo)));
    assert_eq!(keys.chord(save), undo_key);
    assert_eq!(keys.chord(undo), None);
    assert_eq!(keys.find_chord(ShortcutCommand::Undo), None);

    // Another key of the same command stands in where one is named.
    assert_eq!(keys.set_chord(row_of("reload_all"), None), Ok(None));
    let reload = keys.find_chord(ShortcutCommand::ReloadAll);
    assert_eq!(reload, Some(parse("Ctrl+R")));
}

#[test]
fn resetting_a_shortcut_gives_the_key_it_took_back_to_its_owner() {
    let mut keys = Keymap::default();
    let (save, undo) = (row_of("save_scene"), row_of("undo"));
    let undo_key = keys.chord(undo);
    keys.set_chord(save, undo_key).unwrap();
    keys.reset_chord(save).unwrap();
    assert_eq!(keys, Keymap::default());

    // The owner chose another key meanwhile and keeps it.
    let other = Some(parse("Ctrl+F12"));
    keys.set_chord(save, undo_key).unwrap();
    keys.set_chord(undo, other).unwrap();
    keys.reset_chord(save).unwrap();
    assert_eq!(keys.chord(undo), other);
}

#[test]
fn keys_that_would_lock_a_person_out_or_take_plain_typing_are_refused() {
    let mut keys = Keymap::default();
    let release = row_of("release_game_input");
    let release_key = keys.chord(release);
    let refused = [
        (release, None),
        (release, Some(parse("G"))),
        (row_of("undo"), release_key),
        (row_of("save_scene"), Some(parse("S"))),
        (row_of("undo"), Some(KeyChord::new(KeyCode::Escape))),
    ];
    for (row, chord) in refused {
        let name = SHORTCUTS[row].name;
        assert!(keys.set_chord(row, chord).is_err(), "{name}: {chord:?}");
    }
    assert_eq!(keys, Keymap::default());
}

#[test]
fn the_file_keeps_changed_keys_only_and_a_broken_one_is_told() {
    let folder = tempfile::tempdir().unwrap();
    let file = folder.path().join("person/editor_preferences.json");
    assert_eq!(Preferences::read(&file).unwrap(), Preferences::default());

    // Two shortcuts that swapped their keys, and one without a key.
    let mut preferences = Preferences::default();
    let keys = &mut preferences.keys;
    let (to_move, to_scale) = (row_of("gizmo_move"), row_of("gizmo_scale"));
    let (move_key, scale_key) = (keys.chord(to_move), keys.chord(to_scale));
    keys.set_chord(to_move, scale_key).unwrap();
    keys.set_chord(to_scale, move_key).unwrap();
    keys.set_chord(row_of("rename_selected"), None).unwrap();
    assert_eq!(keys.to_json().members().len(), 3);
    preferences.write(&file).unwrap();
    assert_eq!(Preferences::read(&file).unwrap(), preferences);

    let partly_wrong = r#"{"Shortcuts": {"save_scene": "S", "not_a_shortcut": "F4", "undo": "Hyper+Z",
        "redo": 3, "play_faster": "Ctrl+Z", "release_game_input": ""}}"#;
    fs::write(&file, partly_wrong).unwrap();
    let read = Preferences::read(&file).unwrap();
    let key_of = |name| read.keys.chord(row_of(name));
    assert_eq!(key_of("save_scene"), Some(parse("Ctrl+S")));
    assert_eq!(key_of("release_game_input"), Some(parse("Shift+F1")));
    // The person's choice wins over the key another shortcut starts with.
    assert_eq!(key_of("play_faster"), Some(parse("Ctrl+Z")));
    assert_eq!(key_of("undo"), None);

    // Never is null, and a value that is no time counts as the first one.
    let mut idle = Preferences::default();
    for minutes in [Some(5), Some(15), None] {
        idle.idle_engine_exit_minutes = minutes;
        idle.write(&file).unwrap();
        let read = Preferences::read(&file).unwrap();
        assert_eq!(read.idle_engine_exit_minutes, minutes);
    }
    for wrong in ["0", "-1", "\"15\"", "1.5"] {
        fs::write(&file, format!("{{\"IdleEngineExitMinutes\": {wrong}}}")).unwrap();
        let read = Preferences::read(&file).unwrap();
        assert_eq!(read.idle_engine_exit_minutes, Some(15), "{wrong}");
    }

    fs::write(&file, "not json").unwrap();
    assert!(Preferences::read(&file).is_err());
}

#[test]
fn preferences_that_cannot_be_read_are_kept_beside_the_new_ones() {
    let yard = Yard::new();
    let file = yard.preferences_file();
    let broken = r#"{"Shortcuts": {"save_scene": "F4""#;
    let yard = yard.reopen_after(|| fs::write(&file, broken).unwrap());
    let status = yard.status();
    assert!(
        status.contains("editor_preferences.json.broken"),
        "{status}"
    );
    assert!(!yard.preferences_file().exists());
    let kept = yard.folder.path().join("editor_preferences.json.broken");
    assert_eq!(fs::read_to_string(kept).unwrap(), broken);
}
