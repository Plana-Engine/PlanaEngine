//! Levels that each show one part of the engine.

pub mod ai_showcase;
pub mod choice_item;
pub mod destruction_showcase;
pub mod escape_showcase;
pub mod input_action;
pub mod interaction_showcase;
pub mod level_variants;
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
pub mod weather_showcase;

use plana_gameplay::game::{Game, GameSystems, GameTypes};
use plana_gameplay::input_names::CharacterActions;

use crate::destruction_showcase::iron_balls;
use crate::input_action::InputAction;
use crate::magic_showcase::{film_shots, spell_cast, timed_effects};
use crate::material_showcase::aged_units;
use crate::sequence_showcase::stage;
use crate::sound_showcase::{headphone_switch, speakers};
use crate::toon_showcase::toon_stage;
use crate::ui_showcase::{
    bag, hero, hero_stage, hero_view, report, scan, scan_view, schedule, settings_form, storage,
    ui_pages, workbench, workbench_stage, workbench_view,
};
use crate::weather_showcase::weather_picker;

pub struct Showcase;

plana_dylib::game_library!(Showcase);

impl Game for Showcase {
    fn name(&self) -> &'static str {
        "showcase"
    }

    fn register_types(&self, types: &mut GameTypes) {
        types.input_actions(CharacterActions {
            crouch: Some(InputAction::Crouch),
            interact: Some(InputAction::Interact),
            interact_next: Some(InputAction::InteractNext),
            jump: Some(InputAction::Jump),
            sprint: Some(InputAction::Sprint),
        });
        quit_action::register_types(types);
        view_camera::register_types(types);
        level_variants::register_types(types);
        aged_units::register_types(types);
        toon_stage::register_types(types);
        weather_picker::register_types(types);
        spell_cast::register_types(types);
        timed_effects::register_types(types);
        film_shots::register_types(types);
        iron_balls::register_types(types);
        ui_pages::register_types(types);
        bag::register_types(types);
        schedule::register_types(types);
        report::register_types(types);
        hero::register_types(types);
        hero_stage::register_types(types);
        hero_view::register_types(types);
        scan::register_types(types);
        scan_view::register_types(types);
        settings_form::register_types(types);
        storage::register_types(types);
        workbench::register_types(types);
        workbench_stage::register_types(types);
        workbench_view::register_types(types);
        play::register_types(types);
        interaction_showcase::register_types(types);
        ai_showcase::register_types(types);
        stage::register_types(types);
        speakers::register_types(types);
        headphone_switch::register_types(types);
        escape_showcase::register_types(types);
        marsh_showcase::register_types(types);
    }

    fn add_systems(&self, systems: &mut GameSystems) {
        quit_action::add_systems(systems);
        view_camera::add_systems(systems);
        level_variants::add_systems(systems);
        aged_units::add_systems(systems);
        toon_stage::add_systems(systems);
        weather_picker::add_systems(systems);
        spell_cast::add_systems(systems);
        timed_effects::add_systems(systems);
        film_shots::add_systems(systems);
        iron_balls::add_systems(systems);
        ui_pages::add_systems(systems);
        bag::add_systems(systems);
        report::add_systems(systems);
        hero::add_systems(systems);
        hero_stage::add_systems(systems);
        scan::add_systems(systems);
        settings_form::add_systems(systems);
        storage::add_systems(systems);
        workbench::add_systems(systems);
        workbench_stage::add_systems(systems);
        play::add_systems(systems);
        interaction_showcase::add_systems(systems);
        ai_showcase::add_systems(systems);
        stage::add_systems(systems);
        speakers::add_systems(systems);
        headphone_switch::add_systems(systems);
        escape_showcase::add_systems(systems);
        marsh_showcase::add_systems(systems);
    }
}
