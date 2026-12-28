//! The pages of the UI level, without the character window.

use plana_core::math::Vec2;
use plana_core::string_id::StringId;
use plana_core::ui_control::UiControlValue;
use plana_gameplay::ui::UiActionRequest;
use plana_world::components::{Camera, PointLight};
use plana_world::player_settings::{GraphicsQuality, GraphicsSettings};
use showcase::ui_showcase::bag::shown::Bag;
use showcase::ui_showcase::report::shown::Report;
use showcase::ui_showcase::scan::Scan;
use showcase::ui_showcase::schedule::Schedule;
use showcase::ui_showcase::settings_form::shown::SettingsForm;
use showcase::ui_showcase::storage::shown::Storage;
use showcase::ui_showcase::ui_pages::{UiPage, UiPages};
use showcase::ui_showcase::workbench::BenchLight;
use showcase::ui_showcase::workbench::shown::Workbench;

use crate::{Level, row};

#[test]
fn the_pages_turn_in_both_directions_and_one_camera_films() {
    let mut level = Level::start("ui");
    let count = level.shown::<UiPages>().page_count;
    assert_eq!(count, 12);
    level.press("ui_showcase.previous_page");
    assert_eq!(level.shown::<UiPages>().page, count - 1);
    assert!(!level.shown::<UiPages>().menu_open);
    level.press("ui_showcase.next_page");
    assert_eq!(level.shown::<UiPages>().page, 0);
    let cameras = level.world.query::<(&UiPage, &Camera)>();
    let filming = cameras.iter().filter(|(_, camera)| camera.is_active);
    assert_eq!(filming.count(), 1);
}

#[test]
fn every_page_opens_its_screen_without_an_error() {
    let mut level = Level::start("ui");
    assert_eq!(level.open_screens(), ["game://ui/ui_showcase/menu.ui.json"]);
    level.check_open_screens().unwrap();
    for page in 0..level.shown::<UiPages>().page_count {
        level.press_item("ui_showcase.choose_page", page);
        let screen = level.shown::<UiPages>().shown_screen.clone();
        let screen = screen.expect("the page has a screen");
        assert_eq!(
            level.open_screens(),
            [screen.as_str(), "game://ui/ui_showcase/page_bar.ui.json"]
        );
        level.check_open_screens().unwrap();
    }
}

#[test]
fn choosing_a_thing_of_the_bag_describes_it_for_all_three_looks() {
    let mut level = Level::start("ui");
    let bag = level.shown::<Bag>();
    assert_eq!(bag.name_key, "item.compass");
    assert_eq!(bag.items.len(), 7);
    assert_eq!((&*bag.weight, &*bag.fill), ("4.0", "80.0%"));
    level.press_item("ui_showcase.select_item", 1);
    let bag = level.shown::<Bag>();
    assert_eq!(bag.note_key, "item.lantern.note");
    assert_eq!(bag.selections, 1);
    assert!(bag.items[0].resting);
}

#[test]
fn the_results_count_up_line_by_line_and_end_in_one_grade() {
    let mut level = Level::start("ui");
    level.open_page("results");
    assert_eq!(level.shown::<Report>().lines.len(), 0);
    level.ticks(240);
    let report = level.shown::<Report>();
    assert_eq!(report.lines.len(), 5);
    assert_eq!(report.lines[3].amount, "1,840");
    assert_eq!(report.score, "128,400");
    assert_eq!(report.grade_plays, 1);
    level.press("ui_showcase.report_again");
    assert!(!level.shown::<Report>().grade_shown);
}

#[test]
fn the_schedule_board_flips_to_the_event_that_moved_up() {
    let mut level = Level::start("ui");
    level.open_page("schedule");
    level.ticks(200);
    let rows = &level.shown::<Schedule>().rows;
    assert_eq!(rows[0].event[0].key, "event.world_boss");
    let second = rows[1].event[0].key.clone();
    level.ticks(420);
    let event = &level.shown::<Schedule>().rows[0].event[0];
    assert_eq!(event.key, second);
    assert_eq!(event.flap_scale, Vec2::splat(1.0));
}

#[test]
fn the_settings_form_stamps_a_saved_form_until_a_value_changes() {
    let mut level = Level::start("ui");
    level.slide("ui_showcase.set_music", 25.0);
    level.send(UiActionRequest {
        action: StringId::new("ui_showcase.set_name"),
        text: "바다".into(),
        ..UiActionRequest::default()
    });
    let form = level.shown::<SettingsForm>();
    assert_eq!((&*form.music_text, &*form.player_name), ("25", "바다"));
    level.press("ui_showcase.save_settings");
    assert!(level.shown::<SettingsForm>().stamped);
    level.send(UiActionRequest {
        action: StringId::new("ui_showcase.set_subtitles"),
        value: UiControlValue::Checked(false),
        ..UiActionRequest::default()
    });
    assert!(!level.shown::<SettingsForm>().stamped);
    level.press("ui_showcase.reset_settings");
    let form = level.shown::<SettingsForm>();
    assert_eq!((&*form.music_text, &*form.player_name), ("60", "하루"));
}

#[test]
fn a_chosen_graphics_quality_is_kept_for_the_next_run() {
    let quality = |level: &Level| {
        let engine = level.shown::<GraphicsSettings>().quality;
        (engine, level.shown::<SettingsForm>().graphics_quality)
    };
    let mut level = Level::start("ui");
    assert_eq!(quality(&level), (GraphicsQuality::High, 0));
    for (row, expected) in [
        (1, (GraphicsQuality::Medium, 1)),
        (2, (GraphicsQuality::Low, 2)),
        // No such row.
        (7, (GraphicsQuality::Low, 2)),
    ] {
        level.send(UiActionRequest {
            action: StringId::new("ui_showcase.set_quality"),
            value: UiControlValue::Option(row),
            ..UiActionRequest::default()
        });
        assert_eq!(quality(&level), expected);
    }
    let saves = level.saves.path().join("save");
    let again = Level::with("ui", |config| config.files.save_folder = Some(saves));
    assert_eq!(quality(&again), (GraphicsQuality::Low, 2));
}

#[test]
fn dropping_a_thing_on_a_drawer_swaps_the_two_drawers() {
    let mut level = Level::start("ui");
    let picture = |level: &Level, drawer: usize| {
        let storage = level.shown::<Storage>();
        storage.drawers[drawer].picture.clone()
    };
    let drop = |text: &str| UiActionRequest {
        action: StringId::new("ui_showcase.drop_in_drawer"),
        text: text.into(),
        row: Some(row(1)),
        ..UiActionRequest::default()
    };
    let (lantern, compass) = (picture(&level, 0), picture(&level, 1));
    level.send(drop("0"));
    assert_eq!(picture(&level, 1), lantern);
    assert_eq!(picture(&level, 0), compass);
    level.send(drop("no drawer"));
    assert_eq!(picture(&level, 1), lantern);

    level.press("ui_showcase.sort_drawers");
    let storage = level.shown::<Storage>();
    assert!(storage.used > 0);
    for (index, drawer) in (0..).zip(&storage.drawers) {
        assert_eq!(drawer.filled, index < storage.used, "drawer {index}");
    }
}

#[test]
fn the_scan_locks_what_is_in_view_and_a_hit_takes_shield() {
    let mut level = Level::start("ui");
    level.open_page("scan");
    level.ticks(90);
    let scan = level.shown::<Scan>();
    assert!(scan.known);
    assert_eq!(
        scan.targets.iter().filter(|target| target.locked).count(),
        1
    );
    level.press("ui_showcase.take_hit");
    let scan = level.shown::<Scan>();
    assert_eq!(scan.hits, 1);
    assert!(scan.shield < 1.0);
}

#[test]
fn every_part_built_makes_the_lantern_on_the_bench_brighter() {
    let mut level = Level::start("ui");
    level.open_page("workbench");
    let light = |level: &Level| {
        let lights = level.world.query::<(&BenchLight, &PointLight)>();
        lights.first().expect("the lantern shines").1.intensity_lm
    };
    let before = light(&level);
    let scrap = level.shown::<Workbench>().scrap;
    level.press("ui_showcase.build_part");
    let bench = level.shown::<Workbench>();
    assert_eq!(bench.builds, 0);
    assert!(bench.held_ratio > 0.0);
    level.ticks(200);
    let bench = level.shown::<Workbench>();
    assert_eq!((bench.builds, bench.built), (1, true));
    assert_eq!(bench.scrap, scrap - 35);
    assert!(light(&level) > before * 1.5);
    level.press("ui_showcase.build_part");
    level.ticks(120);
    assert_eq!(level.shown::<Workbench>().builds, 1);
}
