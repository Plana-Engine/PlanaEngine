use plana_core::math::Vec2;
use plana_editor::play::PlayState;
use plana_platform::input::KeyCode;

use crate::yard::{FIRST_LAMP, POST, YARD, Yard};

fn play_state(yard: &Yard) -> PlayState {
    PlayState::of(yard.commands.runtime())
}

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
    assert_eq!(play_state(&yard), PlayState::Editing);
}

#[test]
fn the_play_button_plays_and_pauses_and_the_stop_button_stops() {
    let mut yard = Yard::new();
    yard.click("play_pause");
    assert_eq!(play_state(&yard), PlayState::Playing);
    yard.click("play_pause");
    assert_eq!(play_state(&yard), PlayState::Paused);
    yard.click("stop");
    yard.step(1);
    assert_eq!(play_state(&yard), PlayState::Editing);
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
