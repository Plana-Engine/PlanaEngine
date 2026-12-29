//! The material level.

use std::collections::BTreeSet;

use plana_core::math::Vec3;
use plana_world::components::{ChildOf, MaterialOverride};
use showcase::material_showcase::aged_units::AgedUnit;
use showcase::material_showcase::aged_units_view_model::{AgedUnitViewModel, AgedUnitsViewModel};
use showcase::view_camera::ViewCamera;

use crate::Level;

#[test]
fn the_material_level_starts_with_all_five_units_in_view() {
    let level = Level::start("material");
    assert_eq!(level.view::<AgedUnitsViewModel>().units.len(), 5);
    assert!(level.view::<AgedUnitsViewModel>().shows_row);
}

#[test]
fn a_slider_ages_every_part_of_the_chosen_unit_and_of_no_other() {
    let mut level = Level::start("material");
    level.press_item("aged_unit.choose", 1);
    assert_eq!(
        level.view::<AgedUnitsViewModel>().title_key,
        "aged_unit.wet"
    );
    let shown = level.view::<AgedUnitViewModel>();
    assert!(shown.shown);
    assert!(shown.wetness > 0.0);
    level.slide("aged_unit.set_wetness", 0.0);
    level.slide("aged_unit.set_wear", 100.0);
    level.ticks(300);

    let mut checked = BTreeSet::new();
    let parts = level.world.query::<(&ChildOf, &MaterialOverride)>();
    for (child_of, material) in &parts {
        let parent = level.world.entities().resolve(&child_of.parent);
        let Some(unit) = parent.and_then(|unit| level.world.get::<AgedUnit>(unit)) else {
            continue;
        };
        let wanted = if unit.order == 1 {
            Vec3::new(0.0, unit.aging.y, 1.0)
        } else {
            unit.aging
        };
        let params = material.shader_params;
        let aging = Vec3::new(params.x, params.y, params.z);
        assert!((aging - wanted).length() < 1e-3, "{}: {aging:?}", unit.name);
        checked.insert(unit.order);
    }
    assert_eq!(checked.len(), 5);

    level.press("aged_unit.reset");
    assert!(level.view::<AgedUnitViewModel>().wear.abs() < 1e-3);
}

#[test]
fn changing_the_unit_keeps_the_view_on_the_same_spot() {
    let mut level = Level::start("material");
    let mut eye_of = |unit| {
        level.press_item("camera_view.choose", 3);
        level.press_item("aged_unit.choose", unit);
        level.ticks(300);
        level.only::<ViewCamera>().eye
    };
    let first = eye_of(0);
    let last = eye_of(4);
    let way = last - first;
    assert!((way - Vec3::new(16.0, 0.0, 0.0)).length() < 1e-2, "{way:?}");
}

#[test]
fn the_material_level_opens_its_screen_without_an_error() {
    let level = Level::start("material");
    assert_eq!(
        level.open_screens(),
        ["game://ui/material_showcase/material_showcase.ui.json"]
    );
    level.check_open_screens().unwrap();
}
