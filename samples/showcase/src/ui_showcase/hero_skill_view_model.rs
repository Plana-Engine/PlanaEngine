//! The ViewModel of the skills: the tree, the skill that is picked in it, and the button that learns it.

use plana_core::angle::{Degrees, Radians};
use plana_core::math::Vec2;
use plana_core::ui_control::UiRowPlace;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::ui::{Actions, UiActions};
use plana_gameplay::view_text::pixels;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::world::params::{Res, ResMut};
use plana_world::{Reflect, Resource, ViewModel};

use super::hero::Hero;
use super::hero_gear_view_model::equip_hero;
use super::hero_view_model::{HeroSelection, picture_of};

/// Middle of the button of each skill in the tree of content/ui/ui_showcase/hero_window.ui.json, in pixels
const SKILL_PLACES: [Vec2; 8] = [
    Vec2::new(280.0, 690.0),
    Vec2::new(150.0, 560.0),
    Vec2::new(410.0, 560.0),
    Vec2::new(80.0, 400.0),
    Vec2::new(280.0, 430.0),
    Vec2::new(480.0, 400.0),
    Vec2::new(280.0, 240.0),
    Vec2::new(280.0, 80.0),
];

/// UI showcase: the skill that is picked in the character window
#[derive(Clone, Debug, PartialEq, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
pub struct HeroSkillSelection {
    /// Of the hero that it was made for
    #[field(transient, read_only)]
    pub hero_changes: u32,
    #[field(transient, read_only)]
    pub skill: u32,
}

#[derive(Clone, Debug, UiActions)]
pub enum HeroSkillAction {
    Select(UiRowPlace),
    Learn,
}

fn teach_hero(
    actions: Actions<HeroSkillAction>,
    selection: Res<HeroSelection>,
    mut picked: ResMut<HeroSkillSelection>,
    mut heroes: Query<&mut Hero>,
) {
    let Some(hero) = selection.find(heroes.iter_mut()) else {
        return;
    };
    if selection.is_new_hero(&mut picked.hero_changes) {
        picked.skill = 0;
    }
    for action in actions.iter() {
        match action {
            HeroSkillAction::Select(row) if (row.item as usize) < hero.skills.len() => {
                picked.skill = row.item;
            }
            HeroSkillAction::Learn => hero.learn(picked.skill as usize),
            HeroSkillAction::Select(_) => {}
        }
    }
}

/// UI showcase: a skill in the tree, as the screen places it
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct HeroSkillItem {
    pub left: String,
    pub top: String,
    pub icon: String,
    pub level: String,
    pub known: bool,
    pub open: bool,
    pub selected: bool,
}

/// UI showcase: the line from a skill to the one that opens it
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct HeroLinkItem {
    pub left: String,
    pub top: String,
    pub width: String,
    pub turn: Degrees,
    pub lit: bool,
}

/// UI showcase: the skill tree of the chosen hero
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct HeroSkillsViewModel {
    pub skills: Vec<HeroSkillItem>,
    pub links: Vec<HeroLinkItem>,
    pub points: u32,
}

/// UI showcase: the chosen skill
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct HeroSkillViewModel {
    pub name_key: String,
    pub note_key: String,
    pub icon: String,
    pub level: String,
    pub refused: bool,
}

fn link_between(from: Vec2, to: Vec2, lit: bool) -> HeroLinkItem {
    let way = to - from;
    let middle = (from + to) * 0.5;
    let length = way.length();
    HeroLinkItem {
        left: pixels(middle.x - length * 0.5),
        top: pixels(middle.y),
        width: pixels(length),
        turn: Radians(way.y.atan2(way.x)).into(),
        lit,
    }
}

fn skill_items(hero: &Hero, picked: u32) -> Vec<HeroSkillItem> {
    let skills = (0..).zip(hero.skills.iter().zip(SKILL_PLACES));
    let items = skills.map(|(index, (skill, place))| HeroSkillItem {
        left: pixels(place.x),
        top: pixels(place.y),
        icon: picture_of("icons", skill.icon, ".svg"),
        level: format!("{}/{}", skill.level, skill.max_level),
        known: skill.level > 0,
        open: hero.is_open(skill),
        selected: index == picked,
    });
    items.collect()
}

fn link_items(hero: &Hero) -> Vec<HeroLinkItem> {
    let placed = || hero.skills.iter().zip(SKILL_PLACES);
    let links = placed().filter_map(|(skill, place)| {
        let (_, before) = placed().find(|(before, _)| Some(before.name) == skill.after)?;
        Some(link_between(before, place, skill.level > 0))
    });
    links.collect()
}

fn hero_skills_view_model(
    selection: Res<HeroSelection>,
    picked: Res<HeroSkillSelection>,
    heroes: Query<&Hero>,
) -> HeroSkillsViewModel {
    let Some(hero) = selection.find(heroes.iter()) else {
        return HeroSkillsViewModel::default();
    };
    HeroSkillsViewModel {
        skills: skill_items(hero, picked.skill),
        links: link_items(hero),
        points: hero.skill_points,
    }
}

fn hero_skill_view_model(
    selection: Res<HeroSelection>,
    picked: Res<HeroSkillSelection>,
    heroes: Query<&Hero>,
) -> HeroSkillViewModel {
    let Some(hero) = selection.find(heroes.iter()) else {
        return HeroSkillViewModel::default();
    };
    let Some(skill) = hero.skills.get(picked.skill as usize) else {
        return HeroSkillViewModel::default();
    };
    HeroSkillViewModel {
        name_key: format!("skill.{}", skill.name),
        note_key: format!("skill.{}.note", skill.name),
        icon: picture_of("icons", skill.icon, ".svg"),
        level: format!("{} / {}", skill.level, skill.max_level),
        refused: !hero.can_learn(skill),
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.resource::<HeroSkillSelection>();
    types.ui_actions::<HeroSkillAction>();
    types.view_model(hero_skills_view_model);
    types.view_model(hero_skill_view_model);
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::Gameplay, teach_hero)
        .after(equip_hero);
}
