//! The ViewModel of the units: which one is chosen, what the buttons and sliders do, and the values that are shown. The
//! Model is `aged_units`.

use plana_core::math::{Vec3, WorldPosition};
use plana_core::ui_control::UiRowPlace;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::ui::{Actions, UiActions};
use plana_world::components::Transform;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::world::params::{Res, ResMut};
use plana_world::{Reflect, Resource, ViewModel};

use crate::material_showcase::aged_units::{AgedUnit, age_units};
use crate::view_camera::{ViewCamera, film_view};
use crate::view_camera_view_model::{CameraViewAction, choose_view};

/// Material showcase: the chosen unit
#[derive(Clone, Debug, PartialEq, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
pub struct AgedUnitChoice {
    /// Its place in the row, from 0
    #[field(transient, read_only)]
    pub unit: u32,
    /// How often a unit or a view was picked
    #[field(transient, read_only)]
    pub changes: u32,
}

/// What the player does with the units. The sliders go from 0 to 100.
#[derive(Clone, Debug, UiActions)]
pub enum AgedUnitAction {
    Choose(UiRowPlace),
    SetWetness(f32),
    SetDirt(f32),
    SetWear(f32),
    Reset,
}

pub(crate) fn choose_unit(
    actions: Actions<AgedUnitAction>,
    views: Actions<CameraViewAction>,
    mut units: Query<(&mut AgedUnit, &Transform)>,
    mut choice: ResMut<AgedUnitChoice>,
    mut cameras: Query<&mut ViewCamera>,
) {
    let mut units: Vec<_> = units.iter_mut().collect();
    let Some(film) = cameras.first_mut().filter(|_| !units.is_empty()) else {
        return;
    };
    units.sort_by_key(|(unit, _)| unit.order);
    for (unit, _) in &mut units {
        if !unit.placed {
            unit.goal = unit.aging;
            unit.shown = unit.aging;
            unit.placed = true;
        }
    }

    let count = units.len() as u32;
    choice.unit = choice.unit.min(count - 1);
    choice.changes += views.iter().count() as u32;
    for action in actions.iter() {
        let chosen = &mut *units[choice.unit as usize].0;
        match action {
            AgedUnitAction::Choose(row) if row.item < count => {
                choice.unit = row.item;
                film.view = film.view.max(1);
                choice.changes += 1;
            }
            AgedUnitAction::Choose(_) => {}
            AgedUnitAction::SetWetness(percent) => chosen.goal.x = 0.01 * percent,
            AgedUnitAction::SetDirt(percent) => chosen.goal.y = 0.01 * percent,
            AgedUnitAction::SetWear(percent) => chosen.goal.z = 0.01 * percent,
            AgedUnitAction::Reset => chosen.goal = chosen.aging,
        }
    }

    // The first view shows the whole row, the others are the same for each unit, so that they compare the same spot.
    film.origin = if film.view == 0 {
        Vec3::ZERO
    } else {
        let place = units[choice.unit as usize].1;
        let from_middle = place.position.offset_from(WorldPosition::default());
        from_middle.as_vec3()
    };
}

/// Material showcase: a unit to pick
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct AgedUnitItem {
    pub name_key: String,
    pub label_position: WorldPosition,
    pub selected: bool,
}

/// Material showcase: the units and the title of what the camera films
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct AgedUnitsViewModel {
    pub units: Vec<AgedUnitItem>,
    pub shows_row: bool,
    /// Goes up with every pick, to play the title again
    pub changes: u32,
    pub title_key: String,
    pub note_key: String,
}

/// Material showcase: the chosen unit
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct AgedUnitViewModel {
    /// False while the camera films the whole row
    pub shown: bool,
    /// 0 to 100
    pub wetness: f32,
    /// 0 to 100
    pub dirt: f32,
    /// 0 to 100
    pub wear: f32,
}

fn aged_units_view_model(
    units: Query<(&AgedUnit, &Transform)>,
    cameras: Query<&ViewCamera>,
    choice: Res<AgedUnitChoice>,
) -> AgedUnitsViewModel {
    let mut units: Vec<_> = units.iter().collect();
    units.sort_by_key(|(unit, _)| unit.order);
    let (Some(film), Some((chosen, _))) = (cameras.first(), units.get(choice.unit as usize)) else {
        return AgedUnitsViewModel::default();
    };
    let shows_row = film.view == 0;
    let name_key_of = |unit: &AgedUnit| format!("aged_unit.{}", unit.name);
    let items = (0..)
        .zip(&units)
        .map(|(index, (unit, place))| AgedUnitItem {
            name_key: name_key_of(unit),
            label_position: place.position.translated(unit.label_offset_m),
            selected: !shows_row && index == choice.unit,
        });
    let title_key = if shows_row {
        "material_showcase.row_title".into()
    } else {
        name_key_of(chosen)
    };
    AgedUnitsViewModel {
        shows_row,
        changes: choice.changes,
        note_key: format!("{title_key}.note"),
        title_key,
        units: items.collect(),
    }
}

fn aged_unit_view_model(
    units: Query<&AgedUnit>,
    cameras: Query<&ViewCamera>,
    choice: Res<AgedUnitChoice>,
) -> AgedUnitViewModel {
    let mut units: Vec<_> = units.iter().collect();
    units.sort_by_key(|unit| unit.order);
    let (Some(film), Some(chosen)) = (cameras.first(), units.get(choice.unit as usize)) else {
        return AgedUnitViewModel::default();
    };
    let to_percent = |part: f32| (100.0 * part).round();
    AgedUnitViewModel {
        shown: film.view != 0,
        wetness: to_percent(chosen.goal.x),
        dirt: to_percent(chosen.goal.y),
        wear: to_percent(chosen.goal.z),
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.resource::<AgedUnitChoice>();
    types.ui_actions::<AgedUnitAction>();
    types.view_model(aged_units_view_model);
    types.view_model(aged_unit_view_model);
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::Gameplay, choose_unit)
        .after(choose_view)
        .before(film_view)
        .before(age_units);
}
