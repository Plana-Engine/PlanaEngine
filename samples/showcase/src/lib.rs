//! Levels that each show one part of the engine.

pub mod ai_showcase;
pub mod choice_item;
pub mod destruction_showcase;
pub mod escape_showcase;
pub mod input_action;
pub mod interaction_showcase;
pub mod level_variants;
pub mod level_variants_view_model;
pub mod magic_showcase;
pub mod marsh_showcase;
pub mod material_showcase;
pub mod play;
pub mod quit_action;
pub mod sequence_showcase;
pub mod sound_showcase;
pub mod toon_showcase;
pub mod ui_showcase;
pub mod view_camera;
pub mod view_camera_view_model;
pub mod weather_showcase;

use plana_gameplay::game::{Game, GameSystems, GameTypes};

use crate::destruction_showcase::{iron_balls, level_keys};
use crate::input_action::{InputAction, InputAxis};
use crate::magic_showcase::{caster_hands, film_shots, spell_cast, timed_effects};
use crate::material_showcase::{aged_units, aged_units_camera, aged_units_view_model};
use crate::sequence_showcase::{cutscene_button, video_button};
use crate::sound_showcase::{headphone_switch, speakers};
use crate::toon_showcase::{
    toon_camera, toon_character, toon_looks, toon_looks_view_model, toon_stage,
};
use crate::ui_showcase::{
    bag, bag_view_model, hero, hero_camera, hero_gear_view_model, hero_level_view_model,
    hero_line_view_model, hero_skill_view_model, hero_view_model, report, report_view_model, scan,
    scan_camera, scan_view_model, schedule, schedule_view_model, settings_form,
    settings_form_view_model, storage, storage_view_model, ui_pages, ui_pages_view_model,
    workbench, workbench_camera, workbench_light, workbench_view_model,
};
use crate::weather_showcase::{weather_picker, weather_picker_view_model};

pub struct Showcase;

plana_dylib::game_library!(Showcase);

impl Game for Showcase {
    fn name(&self) -> &'static str {
        "showcase"
    }

    fn register_types(&self, types: &mut GameTypes) {
        types.input_actions::<InputAction>();
        types.input_axes::<InputAxis>();
        quit_action::register_types(types);
        view_camera::register_types(types);
        view_camera_view_model::register_types(types);
        level_variants::register_types(types);
        level_variants_view_model::register_types(types);
        aged_units::register_types(types);
        aged_units_camera::register_types(types);
        aged_units_view_model::register_types(types);
        toon_looks::register_types(types);
        toon_looks_view_model::register_types(types);
        toon_camera::register_types(types);
        weather_picker::register_types(types);
        weather_picker_view_model::register_types(types);
        spell_cast::register_types(types);
        caster_hands::register_types(types);
        timed_effects::register_types(types);
        film_shots::register_types(types);
        iron_balls::register_types(types);
        level_keys::register_types(types);
        ui_pages::register_types(types);
        ui_pages_view_model::register_types(types);
        bag::register_types(types);
        bag_view_model::register_types(types);
        schedule::register_types(types);
        schedule_view_model::register_types(types);
        report::register_types(types);
        report_view_model::register_types(types);
        hero::register_types(types);
        hero_view_model::register_types(types);
        hero_level_view_model::register_types(types);
        hero_gear_view_model::register_types(types);
        hero_skill_view_model::register_types(types);
        hero_line_view_model::register_types(types);
        hero_camera::register_types(types);
        scan::register_types(types);
        scan_camera::register_types(types);
        scan_view_model::register_types(types);
        settings_form::register_types(types);
        settings_form_view_model::register_types(types);
        storage::register_types(types);
        storage_view_model::register_types(types);
        workbench::register_types(types);
        workbench_view_model::register_types(types);
        workbench_camera::register_types(types);
        workbench_light::register_types(types);
        play::register_types(types);
        interaction_showcase::register_types(types);
        ai_showcase::register_types(types);
        cutscene_button::register_types(types);
        video_button::register_types(types);
        speakers::register_types(types);
        headphone_switch::register_types(types);
        escape_showcase::register_types(types);
        marsh_showcase::register_types(types);
    }

    fn add_systems(&self, systems: &mut GameSystems) {
        quit_action::add_systems(systems);
        view_camera::add_systems(systems);
        view_camera_view_model::add_systems(systems);
        level_variants::add_systems(systems);
        level_variants_view_model::add_systems(systems);
        aged_units::add_systems(systems);
        aged_units_view_model::add_systems(systems);
        aged_units_camera::add_systems(systems);
        toon_looks_view_model::add_systems(systems);
        toon_character::add_systems(systems);
        toon_camera::add_systems(systems);
        toon_stage::add_systems(systems);
        weather_picker_view_model::add_systems(systems);
        spell_cast::add_systems(systems);
        caster_hands::add_systems(systems);
        timed_effects::add_systems(systems);
        film_shots::add_systems(systems);
        iron_balls::add_systems(systems);
        level_keys::add_systems(systems);
        ui_pages::add_systems(systems);
        ui_pages_view_model::add_systems(systems);
        bag_view_model::add_systems(systems);
        report_view_model::add_systems(systems);
        hero_view_model::add_systems(systems);
        hero_level_view_model::add_systems(systems);
        hero_gear_view_model::add_systems(systems);
        hero_skill_view_model::add_systems(systems);
        hero_line_view_model::add_systems(systems);
        hero::add_systems(systems);
        hero_camera::add_systems(systems);
        scan::add_systems(systems);
        scan_camera::add_systems(systems);
        scan_view_model::add_systems(systems);
        settings_form_view_model::add_systems(systems);
        storage_view_model::add_systems(systems);
        workbench_view_model::add_systems(systems);
        workbench_camera::add_systems(systems);
        workbench_light::add_systems(systems);
        play::add_systems(systems);
        interaction_showcase::add_systems(systems);
        ai_showcase::add_systems(systems);
        cutscene_button::add_systems(systems);
        video_button::add_systems(systems);
        speakers::add_systems(systems);
        headphone_switch::add_systems(systems);
        escape_showcase::add_systems(systems);
        marsh_showcase::add_systems(systems);
    }
}
