//! Screens that games often have, each in a style of its own.

pub mod bag;
pub mod report;
pub mod roster;
pub mod roster_stage;
pub mod roster_view;
pub mod scan;
pub mod schedule;
pub mod settings_form;
pub mod storage;
pub mod ui_pages;
pub mod workbench;

use plana_core::string_id::StringId;

fn item_picture(kind: StringId) -> String {
    format!("game://ui/ui_showcase/items/{kind}.png")
}
