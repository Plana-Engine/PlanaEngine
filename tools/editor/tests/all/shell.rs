use plana_core::input::{InputFrame, KeyCode};
use plana_core::json_object;
use plana_core::math::Vec2;
use plana_editor::play::PlayState;

use crate::yard::{FIRST_LAMP, POST, YARD, Yard, scene, yard as yard_scene};

#[test]
fn the_menu_bar_the_toolbar_and_one_page_of_every_region_show() {
    let yard = Yard::new();
    let bar = yard.node("menu_bar");
    assert_eq!(bar.min_pixels, Vec2::ZERO);
    assert_eq!(bar.size_pixels.x, 1280.0);
    for page in ["page_outliner", "page_details"] {
        let area = yard.node(page);
        assert!(area.min_pixels.y > bar.size_pixels.y, "{page}");
        assert!(
            area.size_pixels.x > 100.0 && area.size_pixels.y > 100.0,
            "{page}"
        );
    }
    let toolbar = yard.node("toolbar");
    assert_eq!(toolbar.min_pixels.y, bar.max_pixels().y);
    assert_eq!(toolbar.size_pixels.x, 1280.0);
    let view = yard.node("page_viewport");
    assert_eq!(view.min_pixels.y, toolbar.max_pixels().y);
    assert!(view.size_pixels.x > 100.0 && view.size_pixels.y > 100.0);
    assert!(!yard.shows("menu_file_popup"));
    let status_bar = yard.node("status_bar");
    assert_eq!(status_bar.size_pixels.x, 1280.0);
    assert_eq!(status_bar.max_pixels().y, 720.0);
    assert_eq!(yard.play_state(), PlayState::Editing);
}

#[test]
fn the_play_button_plays_and_pauses_and_the_stop_button_stops() {
    let mut yard = Yard::new();
    yard.click("play_pause");
    assert_eq!(yard.play_state(), PlayState::Playing);
    yard.click("play_pause");
    assert_eq!(yard.play_state(), PlayState::Paused);
    yard.click("stop");
    yard.step(1);
    assert_eq!(yard.play_state(), PlayState::Editing);
}

#[test]
fn a_menu_opens_on_a_click_and_closes_on_a_click_elsewhere() {
    let mut yard = Yard::new();
    let button = yard.node("menu_file");
    yard.click("menu_file");
    let popup = yard.node("menu_file_popup");
    let under = button.min_pixels + Vec2::new(0.0, button.size_pixels.y);
    assert_eq!(popup.min_pixels, under);
    assert!(popup.size_pixels.y > 24.0 * 4.0);

    yard.click("page_details");
    assert!(!yard.shows("menu_file_popup"));
    yard.click("menu_file");
    assert_eq!(yard.node("menu_file_popup").size_pixels, popup.size_pixels);
}

#[test]
fn escape_closes_an_open_menu_and_the_keys_under_it_do_nothing() {
    let mut yard = Yard::new();
    yard.select(&[POST]);
    yard.click("menu_file");
    yard.press(KeyCode::Delete, &[]);
    assert_eq!(yard.selected(), [POST]);

    yard.press(KeyCode::Escape, &[]);
    assert!(!yard.shows("menu_file_popup"));
    assert_eq!(yard.selected(), [POST]);
    yard.press(KeyCode::Escape, &[]);
    assert_eq!(yard.selected(), [""; 0]);
}

#[test]
fn a_deleted_entity_comes_back_with_undo_and_stays_selected() {
    let mut yard = Yard::new();
    let before = yard.count_entities();
    yard.select(&[FIRST_LAMP]);
    yard.press(KeyCode::Delete, &[]);
    assert_eq!(yard.count_entities(), before - 2);
    yard.press(KeyCode::KeyZ, &[KeyCode::LeftControl]);
    assert_eq!(yard.count_entities(), before);
    assert_eq!(yard.selected(), [FIRST_LAMP]);
}

#[test]
fn rename_keeps_to_its_entity_and_takes_no_blank_or_unchanged_name() {
    let mut yard = Yard::new();
    yard.select(&[POST]);
    yard.press(KeyCode::F2, &[]);
    assert!(yard.shows("dialog_field"));
    yard.submit();
    assert!(!yard.shows("dialog_field"));
    assert!(yard.commands.runtime().scene_edits().is_empty());

    // What is selected while the dialog is open does not change what it renames.
    yard.press(KeyCode::F2, &[]);
    yard.select(&[FIRST_LAMP]);
    yard.type_text("  beacon ");
    yard.submit();
    let name_of = |yard: &Yard, uuid| yard.world().name_of(yard.find(uuid)).to_owned();
    assert_eq!(name_of(&yard, FIRST_LAMP), "Lamp");
    assert!(name_of(&yard, POST).ends_with("beacon"));
}

#[test]
fn ctrl_s_writes_the_scene_and_the_next_start_reads_it() {
    let mut yard = Yard::new();
    let before = yard.count_entities();
    yard.select(&[POST]);
    yard.press(KeyCode::Delete, &[]);
    assert!(!yard.commands.runtime().scene_edits().is_empty());
    yard.press(KeyCode::KeyS, &[KeyCode::LeftControl]);
    assert!(yard.commands.runtime().scene_edits().is_empty());
    let written = std::fs::read_to_string(yard.file(YARD)).unwrap();
    assert!(!written.contains(POST) && written.contains(FIRST_LAMP));

    let yard = yard.reopen();
    assert_eq!(yard.count_entities(), before - 1);
}

#[test]
fn the_toolbar_undoes_and_redoes_what_the_create_menu_made() {
    let mut yard = Yard::new();
    let before = yard.count_entities();
    yard.run_by_name("Create: Cube");
    assert_eq!(yard.count_entities(), before + 1);
    let made = yard.selected();
    yard.click("toolbar_undo");
    assert_eq!(yard.count_entities(), before);
    yard.click("toolbar_redo");
    assert_eq!(yard.count_entities(), before + 1);
    yard.find(&made[0]);
}

#[test]
fn an_undo_after_another_scene_was_opened_only_says_why_it_does_nothing() {
    let mut yard = Yard::new();
    yard.run_by_name("Create: Cube");
    yard.run("scene_new", json_object! {});
    yard.press(KeyCode::KeyZ, &[KeyCode::LeftControl]);
    let status = yard.status();
    assert!(status.starts_with("Undo: A scene was loaded"), "{status}");
}

#[test]
fn a_command_that_is_searched_can_open_the_next_dialog() {
    let mut yard = Yard::new();
    yard.select(&[POST]);
    yard.run_by_name("add comp");
    assert!(yard.shows("dialog_choices"));
    assert_eq!(yard.dialog().title, "Add component");
    yard.press(KeyCode::Escape, &[]);
    assert!(!yard.shows("dialog_box"));

    // The rows of a menu keep their order: the empty entity, the cube, the sphere.
    yard.press(KeyCode::KeyP, &[KeyCode::LeftControl]);
    yard.type_text("create: ");
    yard.press(KeyCode::Down, &[]);
    yard.press(KeyCode::Down, &[]);
    yard.click("dialog_confirm");
    let made = yard.selected();
    assert_eq!(yard.world().name_of(yard.find(&made[0])), "Sphere");
}

#[test]
fn a_tab_shows_its_page_and_hides_the_others_of_the_region() {
    let mut yard = Yard::new();
    for (tab, page, hidden) in [
        ("tab_profiler", "page_profiler", "page_output_log"),
        ("tab_output_log", "page_output_log", "page_profiler"),
        ("tab_env_mixer", "page_env_mixer", "page_details"),
    ] {
        yard.click(tab);
        assert!(yard.shows(page) && !yard.shows(hidden), "{page}");
    }
}

#[test]
fn the_bottom_panel_hides_and_a_button_of_the_status_bar_brings_it_back() {
    let mut yard = Yard::new();
    let view_height = |yard: &Yard| yard.node("viewport_image").size_pixels.y;
    let before = view_height(&yard);
    for page in ["profiler", "ai_chat", "changes", "timeline"] {
        // The buttons are there only while the panel is hidden.
        let button = format!("status_{page}");
        assert!(!yard.shows(&button));
        yard.click("bottom_hide");
        assert!(view_height(&yard) > before + 200.0);
        yard.click(&button);
        assert!(yard.shows(&format!("page_{page}")), "{page}");
        assert_eq!(view_height(&yard), before);
    }
}

#[test]
fn a_click_on_a_menu_row_within_one_frame_does_not_reach_the_view_behind_it() {
    let mut yard = Yard::new();
    yard.select(&[POST]);
    yard.click("menu_window");
    let popup = yard.node("menu_window_popup");
    let at = popup.min_pixels + popup.size_pixels * Vec2::new(0.5, 0.95);
    assert!(yard.node("viewport_image").contains(at));
    let mut click = InputFrame {
        pointer_position: Some(at),
        ..InputFrame::default()
    };
    click.keys.record(KeyCode::MouseLeft, true);
    click.keys.record(KeyCode::MouseLeft, false);
    yard.commands.runtime_mut().platform().inject_input(click);
    yard.step(2);
    assert!(!yard.shows("menu_window_popup"));
    assert_eq!(yard.selected(), [POST]);
}

#[test]
fn a_click_in_a_window_does_not_reach_the_view_behind_it() {
    let mut yard = Yard::new();
    yard.select(&[POST]);
    let ctrl = [KeyCode::LeftControl];
    for (window, key, held) in [
        ("preferences_window", KeyCode::Comma, &ctrl[..]),
        ("help_window", KeyCode::F1, &[]),
    ] {
        yard.press(key, held);
        let area = yard.node(window);
        for along in [0.02, 0.35, 0.5, 0.98] {
            let at = area.min_pixels + area.size_pixels * Vec2::new(along, 0.995);
            yard.click_at(at, &[]);
        }
        assert_eq!(yard.selected(), [POST], "{window}");
        assert!(!yard.editor.borrow().desk().viewport_has_focus, "{window}");
        yard.press(KeyCode::Escape, &[]);
    }
}

#[test]
fn a_recent_scene_opens_although_another_has_the_same_file_name() {
    const A: &str = "game://scenes/a/level.scene.json";
    const B: &str = "game://scenes/b/level.scene.json";
    let empty = scene(Vec::new());
    let files = [(YARD, &yard_scene()), (A, &empty), (B, &empty)];
    let mut yard = Yard::with_files(&files, |_| {});
    // The Editor remembers the open scene about once a second.
    for path in [A, B, YARD] {
        yard.open(path);
        yard.step(90);
    }
    // Nine rows of its own, then B, then A.
    yard.click("menu_file");
    let popup = yard.node("menu_file_popup").min_pixels;
    let row_of_a = 5.0 + 31.0 * 10.0 + 7.0 + 12.0;
    yard.click_at(popup + Vec2::new(40.0, row_of_a), &[]);
    yard.step(3);
    assert_eq!(yard.commands.runtime().scene_path(), Some(A));

    // The open scene is not listed, so the name alone is clear now.
    yard.run_by_name("open level");
    yard.step(3);
    assert_eq!(yard.commands.runtime().scene_path(), Some(B));
}
