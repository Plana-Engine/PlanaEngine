//! The ViewModel of the voice lines: the list, and the line that is read out while the record is open.

use plana_core::ui_control::UiRowPlace;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::ui::{Actions, UiActions};
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::params::{Res, ResMut};
use plana_world::{Reflect, Resource, ViewModel};

use super::hero::{Hero, HeroPose, pose_heroes};
use super::hero_view_model::{HeroSelection, HeroTab, show_hero};
use crate::choice_item::{ChoiceItem, choice_items};

/// UI showcase: the voice line that is picked in the character window
#[derive(Clone, Debug, PartialEq, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
pub struct HeroLineSelection {
    /// Of the hero that it was made for
    #[field(transient, read_only)]
    pub hero_changes: u32,
    #[field(transient, read_only)]
    pub line: u32,
    /// For how long it has been read
    #[field(transient, read_only)]
    pub read_sec: f32,
}

#[derive(Clone, Debug, UiActions)]
pub enum HeroLineAction {
    Play(UiRowPlace),
}

fn read_line(
    actions: Actions<HeroLineAction>,
    time: Res<FixedTime>,
    selection: Res<HeroSelection>,
    mut picked: ResMut<HeroLineSelection>,
    mut heroes: Query<(&Hero, &mut HeroPose)>,
) {
    if selection.is_new_hero(&mut picked.hero_changes) {
        picked.line = 0;
        picked.read_sec = 0.0;
    }
    let mut is_read = false;
    for (hero, pose) in &mut heroes {
        pose.line = None;
        if !pose.shown || selection.tab != HeroTab::Record {
            continue;
        }
        for HeroLineAction::Play(row) in actions.iter() {
            if (row.item as usize) < hero.lines.len() {
                picked.line = row.item;
                picked.read_sec = 0.0;
            }
        }
        pose.line = Some(picked.line);
        is_read = true;
    }
    picked.read_sec = if is_read {
        picked.read_sec + time.delta_sec
    } else {
        0.0
    };
}

/// UI showcase: the voice lines of the chosen hero
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct HeroLinesViewModel {
    pub lines: Vec<ChoiceItem>,
}

/// UI showcase: the voice line that is spoken
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct HeroLineViewModel {
    pub text_key: String,
    /// How much of the text is shown
    pub shown_ratio: f32,
}

fn hero_lines_view_model(
    selection: Res<HeroSelection>,
    picked: Res<HeroLineSelection>,
    heroes: Query<&Hero>,
) -> HeroLinesViewModel {
    let Some(hero) = selection.find(heroes.iter()) else {
        return HeroLinesViewModel::default();
    };
    let names = hero.lines.iter().map(|line| format!("line.{}", line.name));
    HeroLinesViewModel {
        lines: choice_items(names, picked.line),
    }
}

fn hero_line_view_model(
    selection: Res<HeroSelection>,
    picked: Res<HeroLineSelection>,
    heroes: Query<&Hero>,
) -> HeroLineViewModel {
    let Some(hero) = selection.find(heroes.iter()) else {
        return HeroLineViewModel::default();
    };
    let Some(line) = hero.lines.get(picked.line as usize) else {
        return HeroLineViewModel::default();
    };
    HeroLineViewModel {
        text_key: format!("line.{}.{}", hero.name, line.name),
        shown_ratio: (picked.read_sec / line.read_sec.max(0.01)).min(1.0),
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.resource::<HeroLineSelection>();
    types.ui_actions::<HeroLineAction>();
    types.view_model(hero_lines_view_model);
    types.view_model(hero_line_view_model);
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::Gameplay, read_line)
        .after(show_hero)
        .before(pose_heroes);
}
