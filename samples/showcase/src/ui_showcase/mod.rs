//! Screens that games often have, each in a style of its own.

pub mod bag;
pub mod report;
pub mod roster;
pub mod roster_stage;
pub mod scan;
pub mod schedule;
pub mod settings_form;
pub mod storage;
pub mod ui_pages;
pub mod workbench;

/// "12,480"
fn with_commas(number: u32) -> String {
    let mut text = number.to_string();
    let mut end = text.len();
    while end > 3 {
        end -= 3;
        text.insert(end, ',');
    }
    text
}

/// "80.0%", also a length of a `Node`.
fn percent(ratio: f32) -> String {
    format!("{:.1}%", 100.0 * ratio)
}
