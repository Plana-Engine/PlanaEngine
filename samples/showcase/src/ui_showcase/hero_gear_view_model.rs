//! The ViewModel of the gear: the list, the piece that is picked in it, and the button that equips it.

use plana_core::ui_control::UiRowPlace;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::ui::{Actions, UiActions};
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::world::params::{Res, ResMut};
use plana_world::{Reflect, Resource, ViewModel};

use super::hero::{Hero, HeroGear, equip, gears_in_order, holder_of, in_order};
use super::hero_level_view_model::level_up_hero;
use super::hero_view_model::{HeroSelection, HeroStarItem, picture_of, star_items, value_text};

/// UI showcase: the piece of gear that is picked in the character window
#[derive(Clone, Debug, PartialEq, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
pub struct HeroGearSelection {
    /// Of the hero that it was made for
    #[field(transient, read_only)]
    pub hero_changes: u32,
    #[field(transient, read_only)]
    pub gear: u32,
    /// How often gear was equipped
    #[field(transient, read_only)]
    pub changes: u32,
}

#[derive(Clone, Debug, UiActions)]
pub enum HeroGearAction {
    Select(UiRowPlace),
    Equip,
}

pub(super) fn equip_hero(
    actions: Actions<HeroGearAction>,
    selection: Res<HeroSelection>,
    mut picked: ResMut<HeroGearSelection>,
    mut heroes: Query<&mut Hero>,
    gears: Query<&HeroGear>,
) {
    let mut heroes = in_order(heroes.iter_mut());
    let gears = gears_in_order(gears.iter());
    let chosen = selection.hero as usize;
    if heroes.len() <= chosen || gears.is_empty() {
        return;
    }
    if selection.is_new_hero(&mut picked.hero_changes) {
        let held = gears
            .iter()
            .position(|gear| gear.kind == heroes[chosen].gear);
        picked.gear = held.unwrap_or(0) as u32;
    }
    picked.gear = picked.gear.min(gears.len() as u32 - 1);
    for action in actions.iter() {
        match action {
            HeroGearAction::Select(row) if (row.item as usize) < gears.len() => {
                picked.gear = row.item;
            }
            HeroGearAction::Equip => {
                let kind = gears[picked.gear as usize].kind;
                if heroes[chosen].gear != kind {
                    equip(&mut heroes, chosen, kind);
                    picked.changes += 1;
                }
            }
            HeroGearAction::Select(_) => {}
        }
    }
}

/// UI showcase: a piece of gear in the list
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct HeroGearItem {
    pub name_key: String,
    pub picture: String,
    /// Picture of the hero that holds it
    pub holder: String,
    pub held: bool,
    pub selected: bool,
}

/// UI showcase: all gear
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct HeroGearsViewModel {
    pub gears: Vec<HeroGearItem>,
    /// Goes up with every change, to play a clip again
    pub changes: u32,
}

/// UI showcase: the chosen piece of gear
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct HeroGearViewModel {
    pub name_key: String,
    pub note_key: String,
    pub picture: String,
    pub stat_key: String,
    pub stat: String,
    pub stars: Vec<HeroStarItem>,
    pub equipped: bool,
    pub taken_from_other: bool,
}

fn hero_gears_view_model(
    picked: Res<HeroGearSelection>,
    heroes: Query<&Hero>,
    gears: Query<&HeroGear>,
) -> HeroGearsViewModel {
    let gears = (0..).zip(gears_in_order(gears.iter()));
    let gears = gears.map(|(index, gear)| {
        let holder = holder_of(gear.kind, heroes.iter());
        HeroGearItem {
            name_key: format!("hero_gear.{}", gear.kind),
            picture: picture_of("cards", gear.kind, ".jpg"),
            holder: holder.map_or_else(String::new, |holder| {
                picture_of("heroes", holder.name, ".png")
            }),
            held: holder.is_some(),
            selected: index == picked.gear,
        }
    });
    HeroGearsViewModel {
        gears: gears.collect(),
        changes: picked.changes,
    }
}

fn hero_gear_view_model(
    selection: Res<HeroSelection>,
    picked: Res<HeroGearSelection>,
    heroes: Query<&Hero>,
    gears: Query<&HeroGear>,
) -> HeroGearViewModel {
    let gears = gears_in_order(gears.iter());
    let (Some(hero), Some(gear)) = (
        selection.find(heroes.iter()),
        gears.get(picked.gear as usize),
    ) else {
        return HeroGearViewModel::default();
    };
    let equipped = hero.gear == gear.kind;
    HeroGearViewModel {
        name_key: format!("hero_gear.{}", gear.kind),
        note_key: format!("hero_gear.{}.note", gear.kind),
        picture: picture_of("cards", gear.kind, ".jpg"),
        stat_key: format!("stat.{}", gear.stat),
        stat: format!("+{}", value_text(gear.amount, gear.percent)),
        stars: star_items(gear.stars),
        equipped,
        taken_from_other: !equipped && holder_of(gear.kind, heroes.iter()).is_some(),
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.resource::<HeroGearSelection>();
    types.ui_actions::<HeroGearAction>();
    types.view_model(hero_gears_view_model);
    types.view_model(hero_gear_view_model);
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::Gameplay, equip_hero)
        .after(level_up_hero);
}
