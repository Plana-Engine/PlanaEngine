use log::warn;
use plana_core::json::Json;
use plana_core::math::Vec2;

use crate::yard::Yard;

/// Shows only lines with this word, because every test of the program writes into the same log.
fn open_log(word: &str) -> Yard {
    let mut yard = Yard::new();
    yard.click("tab_output_log");
    yard.click("output_log_search");
    yard.type_text(word);
    yard.step(1);
    assert!(!yard.shows("log_line"));
    yard
}

#[test]
fn new_lines_are_listed_until_they_are_cleared() {
    let mut yard = open_log("cleared");
    warn!("a cleared line");
    yard.step(2);
    let top = |yard: &Yard, node| yard.node(node).min_pixels.y;
    assert_eq!(top(&yard, "log_line"), top(&yard, "output_log_rows"));

    yard.click("output_log_clear");
    yard.step(1);
    assert!(!yard.shows("log_line"));
}

#[test]
fn a_search_finds_lines_by_their_words() {
    let mut yard = open_log("crate");
    warn!("the probe crate fell over");
    yard.step(2);
    yard.type_text(" probe");
    assert!(yard.shows("log_line"));
    yard.type_text(" nothing");
    assert!(!yard.shows("log_line"));
}

#[test]
fn a_picked_line_shows_in_full_until_it_is_picked_again() {
    let mut yard = open_log("picked");
    assert!(!yard.shows("output_log_detail"));
    warn!("a picked line\nof three\nlines");
    yard.step(2);
    yard.click("log_line");
    let height = |yard: &Yard, node| yard.node(node).size_pixels.y;
    assert!(height(&yard, "output_log_detail_text") > 2.0 * height(&yard, "log_line"));
    yard.click("log_line");
    assert!(!yard.shows("output_log_detail"));
}

#[test]
fn a_person_who_reads_further_up_keeps_the_place() {
    let mut yard = open_log("followed");
    for line in 0..200 {
        warn!("followed line {line}");
    }
    yard.step(3);
    let at = yard.middle_of("output_log_rows");
    yard.turn_wheel(at, 20.0);
    let scrolled = |yard: &Yard| {
        yard.editor
            .borrow()
            .shell()
            .scroll_pixels("output_log_rows")
    };
    let place = scrolled(&yard);
    assert!(place > 0.0);
    warn!("one more followed line");
    yard.step(3);
    assert_eq!(scrolled(&yard), place);
    yard.turn_wheel(at, -200.0);
    let end = scrolled(&yard);
    warn!("and one that is followed");
    yard.step(3);
    assert!(scrolled(&yard) > end);
}

#[test]
fn the_status_bar_tells_about_a_scene_file_that_is_gone() {
    let mut yard = Yard::new();
    assert!(!yard.shows("status_problems"));
    let file = yard.file(crate::yard::YARD);
    let scene = std::fs::read(&file).unwrap();
    std::fs::remove_file(&file).unwrap();
    yard.run("content_reload", Json::object());
    yard.step(4);
    assert!(!yard.shows("page_output_log"));
    yard.click("status_problems");
    assert!(yard.shows("page_output_log"));
    assert!(yard.shows("output_log_detail_text"));

    std::fs::write(&file, scene).unwrap();
    yard.run("content_reload", Json::object());
    yard.step(4);
    assert!(!yard.shows("status_problems"));
    assert_ne!(yard.node("page_output_log").size_pixels, Vec2::ZERO);
}
