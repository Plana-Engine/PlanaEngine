//! Screens that games often have, each in a style of its own.

pub mod bag;
pub mod hero;
pub mod hero_stage;
pub mod hero_view;
pub mod report;
pub mod scan;
pub mod scan_view;
pub mod schedule;
pub mod settings_form;
pub mod storage;
pub mod ui_pages;
pub mod workbench;
pub mod workbench_stage;
pub mod workbench_view;

use plana_core::string_id::StringId;

fn item_picture(kind: StringId) -> String {
    format!("game://ui/ui_showcase/items/{kind}.png")
}
