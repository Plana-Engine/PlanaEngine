//! Screens that games often have, each in a style of its own.

pub mod bag;
pub mod bag_view_model;
pub mod hero;
pub mod hero_camera;
pub mod hero_gear_view_model;
pub mod hero_level_view_model;
pub mod hero_line_view_model;
pub mod hero_skill_view_model;
pub mod hero_view_model;
pub mod report;
pub mod report_view_model;
pub mod scan;
pub mod scan_camera;
pub mod scan_view_model;
pub mod schedule;
pub mod schedule_view_model;
pub mod settings_form;
pub mod settings_form_view_model;
pub mod storage;
pub mod storage_view_model;
pub mod ui_pages;
pub mod ui_pages_view_model;
pub mod workbench;
pub mod workbench_camera;
pub mod workbench_light;
pub mod workbench_view_model;

use plana_core::string_id::StringId;

fn item_picture(kind: StringId) -> String {
    format!("game://ui/ui_showcase/items/{kind}.png")
}
