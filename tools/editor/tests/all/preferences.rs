use std::fs;

use plana_core::math::Vec2;
use plana_editor::context::Window;
use plana_editor::help_topics::{HelpShape, fill_help_keys, help_file, parse_help};
use plana_editor::keymap::Keymap;
use plana_editor::preferences::Preferences;
use plana_editor::shell::LANGUAGES;
use plana_editor::shortcuts::{ChordRepeat, KeyChord, SHORTCUTS, ShortcutCommand, find_shortcut};
use plana_platform::input::{InputFrame, KeyCode};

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

fn saved(yard: &Yard) -> Preferences {
    Preferences::read(&yard.preferences_file()).unwrap()
}
fn key_of(yard: &Yard, name: &str) -> Option<String> {
    let keys = yard.editor.borrow().preferences().keys.clone();
    keys.chord(row_of(name)).map(|chord| chord.to_string())
}
fn is_open(yard: &Yard, window: Window) -> bool {
    yard.editor.borrow().desk().open_window == Some(window)
}
/// The two rows over the key list, 24 pixels each.
fn preference_row(yard: &Yard, row: f32) -> Vec2 {
    let rows = yard.node("preference_rows");
    rows.min_pixels + Vec2::new(rows.size_pixels.x * 0.7, 24.0 * row + 12.0)
}

#[test]
fn a_key_is_changed_by_pressing_it_and_kept_for_the_next_start() {
    let mut yard = Yard::new();
    let ctrl = [KeyCode::LeftControl];
    yard.press(KeyCode::Comma, &ctrl);
    assert!(is_open(&yard, Window::Preferences));
    yard.click("preferences_search");
    yard.type_text("Next visualization");
    yard.click("change");
    // The key that a waiting row takes runs nothing, even one that is a shortcut.
    yard.press(KeyCode::F1, &[]);
    assert_eq!(key_of(&yard, "next_visualization").as_deref(), Some("F1"));
    assert_eq!(key_of(&yard, "show_help"), None);
    assert!(is_open(&yard, Window::Preferences));
    // Now F1 is that shortcut's, and opens no help.
    yard.press(KeyCode::F1, &[]);
    assert!(!is_open(&yard, Window::Help));

    yard.click("change");
    yard.press(KeyCode::Escape, &[]);
    assert_eq!(key_of(&yard, "next_visualization").as_deref(), Some("F1"));
    assert!(is_open(&yard, Window::Preferences));
    yard.press(KeyCode::Escape, &[]);
    assert!(!is_open(&yard, Window::Preferences));

    let mut yard = yard.reopen();
    assert_eq!(key_of(&yard, "next_visualization").as_deref(), Some("F1"));
    yard.press(KeyCode::Comma, &ctrl);
    yard.click("preferences_reset_all");
    assert_eq!(key_of(&yard, "next_visualization").as_deref(), Some("F3"));
    assert_eq!(key_of(&yard, "show_help").as_deref(), Some("F1"));
    yard.click("preferences_reset_all");
    assert_eq!(key_of(&yard, "show_help"), None);
}

#[test]
fn the_idle_time_of_engines_that_agents_started_is_typed_in_minutes() {
    let mut yard = Yard::new();
    yard.press(KeyCode::Comma, &[KeyCode::LeftControl]);
    yard.retype(preference_row(&yard, 1.0), "45");
    assert_eq!(saved(&yard).idle_engine_exit_minutes, Some(45));
    for refused in ["soon", "-5", "1.5", "100000"] {
        yard.retype(preference_row(&yard, 1.0), refused);
        assert_eq!(saved(&yard).idle_engine_exit_minutes, Some(45), "{refused}");
    }
    yard.retype(preference_row(&yard, 1.0), "0");
    assert_eq!(saved(&yard).idle_engine_exit_minutes, None);
}

#[test]
fn the_language_changes_at_once_and_stays() {
    let undo = |yard: &Yard| yard.editor.borrow().shell().text("editor.shortcut.undo");
    let mut yard = Yard::new();
    let english = undo(&yard);
    yard.press(KeyCode::Comma, &[KeyCode::LeftControl]);
    let list = preference_row(&yard, 0.0);
    yard.click_at(list, &[]);
    // The options open under the field, 22 pixels each.
    yard.click_at(list + Vec2::new(0.0, 13.0 + 22.0 + 11.0), &[]);
    yard.step(1);
    assert_ne!(undo(&yard), english);
    assert_eq!(saved(&yard).language.as_deref(), Some("ko"));
    let yard = yard.reopen();
    assert_ne!(undo(&yard), english);
}

#[test]
fn f1_shows_and_hides_the_help() {
    let mut yard = Yard::new();
    yard.press(KeyCode::F1, &[]);
    assert!(is_open(&yard, Window::Help));
    assert!(yard.node("help_lines").size_pixels.y > 200.0);
    yard.press(KeyCode::F1, &[]);
    assert!(!yard.shows("help_window"));
    yard.press(KeyCode::F1, &[]);
    yard.click("help_close");
    assert!(!yard.shows("help_window"));

    yard.press(KeyCode::F1, &[]);
    yard.click("help_keys");
    assert!(is_open(&yard, Window::Preferences));
    yard.click("preferences_close");
    assert_eq!(yard.editor.borrow().desk().open_window, None);
}

#[test]
fn the_help_of_every_language_names_only_keys_that_the_editor_has() {
    let content = concat!(env!("CARGO_MANIFEST_DIR"), "/../../engine/content/");
    let topics = LANGUAGES.map(|(language, _)| {
        let file = help_file(language).replace("engine://", content);
        let text = fs::read_to_string(file).unwrap();
        for part in text.split("{keys:").skip(1) {
            let (name, _) = part.split_once('}').unwrap();
            assert!(find_shortcut(name).is_some(), "{language}: {name}");
        }
        let topics = parse_help(&text);
        for topic in &topics {
            assert_ne!(topic.lines, [], "{language}: {}", topic.title);
        }
        topics.len()
    });
    assert!(topics[0] >= 5);
    assert!(topics.iter().all(|count| *count == topics[0]));
}

#[test]
fn help_text_splits_into_topics_and_names_the_keys_of_the_person() {
    let topics = parse_help(
        "ignored\n# One\n\nA line\ngoes on.\n## Head\n- first\n  more\n- `second`\n# Two\nText",
    );
    assert_eq!(topics.len(), 2);
    let lines = &topics[0].lines;
    assert_eq!(lines.len(), 4);
    assert_eq!(lines[0].text, "A line goes on.");
    assert_eq!(lines[1].shape, HelpShape::Heading);
    assert_eq!(lines[2].text, "first more");
    assert_eq!(lines[3].text, "second");
    assert_eq!(topics[1].title, "Two");

    let mut keys = Keymap::default();
    let fill = |keys: &Keymap| fill_help_keys("Press {keys:save_scene}.", keys, "no key");
    assert_eq!(fill(&keys), "Press Ctrl+S.");
    keys.set_chord(row_of("save_scene"), Some(parse("F4")))
        .unwrap();
    assert_eq!(fill(&keys), "Press F4.");
    keys.set_chord(row_of("save_scene"), None).unwrap();
    assert_eq!(fill(&keys), "Press no key.");
}

#[test]
fn a_key_that_gets_a_new_meaning_while_it_is_down_does_not_repeat() {
    const FRAME_SEC: f64 = 1.0 / 60.0;
    let chord = parse("Ctrl+U");
    let mut held = InputFrame::default();
    held.keys.down.set(KeyCode::LeftControl, true);
    held.keys.down.set(KeyCode::KeyU, true);
    let mut repeat = ChordRepeat::default();
    let mut count = |input: &InputFrame| {
        let fires = (0..60).filter(|_| repeat.fires(input, chord, FRAME_SEC));
        fires.count()
    };
    assert_eq!(count(&held), 0);
    let mut pressed = held.clone();
    pressed.keys.record(KeyCode::KeyU, true);
    count(&pressed);
    assert!(count(&held) > 1);
}

#[test]
fn a_quick_shortcut_counts_with_the_modifiers_held_when_its_key_went_down() {
    let save = parse("Ctrl+S");
    let mut input = InputFrame::default();
    input.keys.record(KeyCode::KeyS, true);
    assert!(!save.was_pressed(&input));
    // Within one slow frame Ctrl and S went down and up again.
    let down_at_press = [KeyCode::LeftControl, KeyCode::KeyS].into_iter().collect();
    input.down_at_press = Some(down_at_press);
    assert!(save.was_pressed(&input));
}
