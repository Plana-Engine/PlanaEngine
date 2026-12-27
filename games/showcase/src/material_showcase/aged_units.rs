//! A row of units built from the same materials, each aged in its own way. The sliders of the screen age the chosen
//! unit, and the parts of the unit follow through the shader params of their `MaterialOverride`.

use plana_core::math::{Vec3, WorldPosition, mix, smoothing_blend};
use plana_core::string_id::StringId;
use plana_core::ui_control::UiControlValue;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::ui::UiActionMessage;
use plana_world::components::{ChildOf, MaterialOverride, Transform};
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::Entities;
use plana_world::world::params::{Messages, Res, ResMut};
use plana_world::{Component, Reflect, Resource};

use crate::view_camera::{self, CHOOSE_VIEW, choose_view};

const CHOOSE_UNIT: &str = "material_showcase.choose_unit";
const SET_WETNESS: &str = "material_showcase.set_wetness";
const SET_DIRT: &str = "material_showcase.set_dirt";
const SET_WEAR: &str = "material_showcase.set_wear";
const RESET_UNIT: &str = "material_showcase.reset_unit";

/// Material showcase: ages the layered materials of its children
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Transform))]
pub struct AgedUnit {
    /// Place in the row, from 0
    pub order: u32,
    /// Its texts are the keys aged_unit.<Name> and .note
    pub name: StringId,
    pub label_offset_m: Vec3,
    /// x wetness, y dirt, z wear, each 0 to 1, that the unit starts with
    pub aging: Vec3,
    /// How fast the surfaces follow the sliders
    #[field(default = 3.0)]
    pub follow_per_sec: f32,
    #[field(transient)]
    pub placed: bool,
    #[field(transient)]
    pub goal: Vec3,
    #[field(transient)]
    pub shown: Vec3,
}

/// Material showcase: a unit to pick
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct AgedUnitItem {
    pub name_key: String,
    pub label_position: WorldPosition,
    pub current: bool,
}

/// Material showcase: the chosen unit and view
#[derive(Clone, Debug, PartialEq, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
pub struct AgedUnits {
    #[field(transient, read_only)]
    pub unit: u32,
    #[field(default = true, transient, read_only)]
    pub shows_row: bool,
    #[field(transient, read_only)]
    pub shows_unit: bool,
    /// How often a unit or a view was picked; plays the title again
    #[field(transient, read_only)]
    pub changes: u32,
    #[field(transient, read_only)]
    pub title_key: String,
    #[field(transient, read_only)]
    pub note_key: String,
    /// 0 to 100
    #[field(transient, read_only)]
    pub wetness: f32,
    /// 0 to 100
    #[field(transient, read_only)]
    pub dirt: f32,
    /// 0 to 100
    #[field(transient, read_only)]
    pub wear: f32,
    #[field(transient, read_only)]
    pub units: Vec<AgedUnitItem>,
}

pub(crate) fn choose_unit(
    actions: Messages<UiActionMessage>,
    mut units: Query<(&mut AgedUnit, &Transform)>,
    mut shown: ResMut<AgedUnits>,
    mut film: ResMut<view_camera::shown::ViewCamera>,
) {
    let mut units: Vec<_> = units.iter_mut().collect();
    if units.is_empty() {
        return;
    }
    units.sort_by_key(|(unit, _)| unit.order);
    for (unit, _) in &mut units {
        if !unit.placed {
            unit.goal = unit.aging;
            unit.shown = unit.aging;
            unit.placed = true;
        }
    }

    let count = units.len() as u32;
    shown.unit = shown.unit.min(count - 1);
    for message in actions.iter() {
        let chosen = &mut *units[shown.unit as usize].0;
        let item = message.row.map(|row| row.item);
        match (message.action.text(), item, message.value) {
            (CHOOSE_UNIT, Some(unit), _) if unit < count => {
                shown.unit = unit;
                film.view = film.view.max(1);
                shown.changes += 1;
            }
            (CHOOSE_VIEW, ..) => shown.changes += 1,
            (SET_WETNESS, _, UiControlValue::Slider(percent)) => chosen.goal.x = 0.01 * percent,
            (SET_DIRT, _, UiControlValue::Slider(percent)) => chosen.goal.y = 0.01 * percent,
            (SET_WEAR, _, UiControlValue::Slider(percent)) => chosen.goal.z = 0.01 * percent,
            (RESET_UNIT, ..) => chosen.goal = chosen.aging,
            _ => {}
        }
    }

    let chosen = shown.unit as usize;
    shown.shows_row = film.view == 0;
    shown.shows_unit = !shown.shows_row;
    let items = units.iter().enumerate();
    shown.units = items
        .map(|(index, (unit, place))| AgedUnitItem {
            name_key: format!("aged_unit.{}", unit.name),
            label_position: place.position.translated(unit.label_offset_m),
            current: shown.shows_unit && index == chosen,
        })
        .collect();
    let (unit, place) = &units[chosen];
    shown.title_key = if shown.shows_row {
        "material_showcase.row_title".into()
    } else {
        shown.units[chosen].name_key.clone()
    };
    shown.note_key = format!("{}.note", shown.title_key);
    shown.wetness = (100.0 * unit.goal.x).round();
    shown.dirt = (100.0 * unit.goal.y).round();
    shown.wear = (100.0 * unit.goal.z).round();

    // The first view shows the whole row, the others are the same for each unit, so that they compare the same spot.
    film.origin = if shown.shows_row {
        Vec3::ZERO
    } else {
        place
            .position
            .offset_from(WorldPosition::default())
            .as_vec3()
    };
}

fn age_units(
    entities: &Entities,
    time: Res<FixedTime>,
    mut units: Query<&mut AgedUnit>,
    mut parts: Query<(&ChildOf, &mut MaterialOverride)>,
) {
    for unit in &mut units {
        let blend = smoothing_blend(unit.follow_per_sec, time.delta_sec);
        unit.shown = mix(unit.shown, unit.goal, blend);
    }
    for (child_of, material) in &mut parts {
        let parent = entities.resolve(&child_of.parent);
        if let Some(unit) = parent.and_then(|parent| units.get(parent)) {
            material.shader_params = unit.shown.extend(material.shader_params.w);
        }
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<AgedUnit>();
    types.resource::<AgedUnits>();
    for action in [CHOOSE_UNIT, SET_WETNESS, SET_DIRT, SET_WEAR, RESET_UNIT] {
        types.ui_action(action);
    }
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::Gameplay, choose_unit)
        .after(choose_view);
    systems
        .add(SystemStage::Gameplay, age_units)
        .after(choose_unit);
}
