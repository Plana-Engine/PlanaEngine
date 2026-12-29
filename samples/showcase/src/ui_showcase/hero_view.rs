//! What the character window shows. Its rules are in `hero`.

use plana_core::angle::{Degrees, Radians};
use plana_core::reflect::NamedEnum;
use plana_core::string_id::StringId;
use plana_gameplay::game::GameTypes;
use plana_gameplay::view_text::{percent, pixels};
use plana_world::query::Query;
use plana_world::world::params::Res;
use plana_world::{Reflect, SystemParam, ViewModel};

use super::hero::{
    Carried, Hero, HeroChoice, HeroGear, HeroLine, HeroProgress, HeroSkill, HeroTab, HeroTraining,
    MOST_STARS,
};
use crate::choice_item::{ChoiceItem, choice_items};

/// UI showcase: a hero in the list
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct HeroItem {
    pub portrait: String,
    pub name_key: String,
    pub selected: bool,
    pub resting: bool,
}

/// UI showcase: a tab
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct HeroTabItem {
    pub name_key: String,
    pub selected: bool,
    pub resting: bool,
}

/// UI showcase: a value with what the gear adds
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct HeroStatItem {
    pub name_key: String,
    pub value: String,
    pub bonus: String,
    pub raised: bool,
}

/// UI showcase: a star
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct HeroStarItem {
    pub lit: bool,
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

/// UI showcase: the heroes to choose from
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct HeroListViewModel {
    pub heroes: Vec<HeroItem>,
    /// Goes up with every change, to play a clip again
    pub changes: u32,
    pub turn: Degrees,
}

/// UI showcase: the tabs of the character window
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct HeroTabsViewModel {
    pub tabs: Vec<HeroTabItem>,
    /// Goes up with every change, to play a clip again
    pub changes: u32,
    pub shows_stats: bool,
    pub shows_gear: bool,
    pub shows_skills: bool,
    pub shows_record: bool,
}

/// UI showcase: who the chosen hero is
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct HeroViewModel {
    pub name_key: String,
    pub title_key: String,
    pub latin_key: String,
    pub quote_key: String,
    pub path_key: String,
    pub element_key: String,
    pub element_seal: String,
    pub stars: Vec<HeroStarItem>,
}

/// UI showcase: the level of the chosen hero and what the next one takes
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct HeroLevelViewModel {
    pub level: u32,
    pub max_level: u32,
    pub experience_fill: String,
    pub added_fill: String,
    pub stats: Vec<HeroStatItem>,
    pub materials: u32,
    pub cost: u32,
    pub refused: bool,
    /// Goes up with every level, to play a clip again
    pub level_ups: u32,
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

fn picture_of(folder: &str, name: StringId, extension: &str) -> String {
    format!("game://ui/ui_showcase/{folder}/{name}{extension}")
}

fn value_text(value: f32, is_percent: bool) -> String {
    if is_percent {
        format!("{value:.1}%")
    } else {
        format!("{value:.0}")
    }
}

fn star_items(lit: u32) -> Vec<HeroStarItem> {
    (0..MOST_STARS)
        .map(|star| HeroStarItem { lit: star < lit })
        .collect()
}

fn link_between(from: &HeroSkill, to: &HeroSkill) -> HeroLinkItem {
    let way = to.place - from.place;
    let middle = (from.place + to.place) * 0.5;
    let length = way.length();
    HeroLinkItem {
        left: pixels(middle.x - length * 0.5),
        top: pixels(middle.y),
        width: pixels(length),
        turn: Radians(way.y.atan2(way.x)).into(),
        lit: to.level > 0,
    }
}

/// What the window reads: all that the choices name is there.
struct Chosen<'a> {
    choice: &'a HeroChoice,
    progress: &'a HeroProgress,
    training: &'a HeroTraining,
    found: Carried<'a, &'a Hero>,
    hero: &'a Hero,
    gear: &'a HeroGear,
    skill: &'a HeroSkill,
    line: &'a HeroLine,
}

impl<'a> Chosen<'a> {
    fn find(
        choice: &'a HeroChoice,
        progress: &'a HeroProgress,
        training: &'a HeroTraining,
        found: Carried<'a, &'a Hero>,
    ) -> Option<Self> {
        let hero = *found.heroes.get(choice.hero as usize)?;
        Some(Self {
            choice,
            progress,
            training,
            hero,
            gear: found.gears.get(choice.gear as usize)?,
            skill: hero.skills.get(choice.skill as usize)?,
            line: hero.lines.get(choice.line as usize)?,
            found,
        })
    }

    fn hero_items(&self) -> Vec<HeroItem> {
        let heroes = (0..).zip(&self.found.heroes);
        let items = heroes.map(|(index, hero)| HeroItem {
            portrait: picture_of("heroes", hero.name, ".png"),
            name_key: format!("hero.{}", hero.name),
            selected: index == self.choice.hero,
            resting: index != self.choice.hero,
        });
        items.collect()
    }

    fn tab_items(&self) -> Vec<HeroTabItem> {
        let items = HeroTab::ALL.iter().map(|&(_, tab)| HeroTabItem {
            name_key: match tab {
                HeroTab::Stats => "hero_tab.stats",
                HeroTab::Gear => "hero_tab.gear",
                HeroTab::Skills => "hero_tab.skills",
                HeroTab::Record => "hero_tab.record",
            }
            .into(),
            selected: tab == self.choice.tab,
            resting: tab != self.choice.tab,
        });
        items.collect()
    }

    fn stat_items(&self) -> Vec<HeroStatItem> {
        let levels = self.progress.level.saturating_sub(1) as f32;
        let held = self.found.gears.iter();
        let held: Vec<_> = held.filter(|gear| gear.kind == self.hero.gear).collect();
        let items = self.hero.stats.iter().map(|stat| {
            let raising = held.iter().filter(|gear| gear.stat == stat.name);
            let bonus: f32 = raising.map(|gear| gear.amount).sum();
            let raised = bonus > 0.0;
            HeroStatItem {
                name_key: format!("stat.{}", stat.name),
                value: value_text(stat.base + stat.per_level * levels, stat.percent),
                bonus: if raised {
                    format!("+{}", value_text(bonus, stat.percent))
                } else {
                    String::new()
                },
                raised,
            }
        });
        items.collect()
    }

    fn gear_items(&self) -> Vec<HeroGearItem> {
        let gears = (0..).zip(&self.found.gears);
        let items = gears.map(|(index, gear)| {
            let holder = self.found.holder_of(gear.kind);
            HeroGearItem {
                name_key: format!("hero_gear.{}", gear.kind),
                picture: picture_of("cards", gear.kind, ".jpg"),
                holder: holder.map_or_else(String::new, |holder| {
                    picture_of("heroes", self.found.heroes[holder].name, ".png")
                }),
                held: holder.is_some(),
                selected: index == self.choice.gear,
            }
        });
        items.collect()
    }

    fn skill_items(&self) -> Vec<HeroSkillItem> {
        let skills = (0..).zip(&self.hero.skills);
        let items = skills.map(|(index, skill)| HeroSkillItem {
            left: pixels(skill.place.x),
            top: pixels(skill.place.y),
            icon: picture_of("icons", skill.icon, ".png"),
            level: format!("{}/{}", skill.level, skill.max_level),
            known: skill.level > 0,
            open: self.hero.is_open(skill),
            selected: index == self.choice.skill,
        });
        items.collect()
    }

    fn link_items(&self) -> Vec<HeroLinkItem> {
        let links = self.hero.skills.iter().filter_map(|skill| {
            let before = self.hero.find_skill(skill.after?)?;
            Some(link_between(before, skill))
        });
        links.collect()
    }
}

/// Everything that the character window shows.
#[derive(SystemParam)]
struct HeroWindow<'w> {
    trainings: Query<'w, &'static HeroTraining>,
    heroes: Query<'w, &'static Hero>,
    gears: Query<'w, &'static HeroGear>,
    choice: Res<'w, HeroChoice>,
    progress: Res<'w, HeroProgress>,
}
impl HeroWindow<'_> {
    /// `None` before the first tick, and where a prefab that changed has left fewer things than were chosen.
    fn find_chosen(&self) -> Option<Chosen<'_>> {
        let found = Carried::collect(self.heroes.iter(), self.gears.iter())?;
        Chosen::find(&self.choice, &self.progress, self.trainings.first()?, found)
    }
}

fn view_hero_list(window: HeroWindow) -> HeroListViewModel {
    let Some(chosen) = window.find_chosen() else {
        return HeroListViewModel::default();
    };
    HeroListViewModel {
        heroes: chosen.hero_items(),
        changes: window.choice.hero_changes,
        turn: window.choice.turn,
    }
}

fn view_hero_tabs(window: HeroWindow) -> HeroTabsViewModel {
    let Some(chosen) = window.find_chosen() else {
        return HeroTabsViewModel::default();
    };
    let tab = window.choice.tab;
    HeroTabsViewModel {
        tabs: chosen.tab_items(),
        changes: window.choice.tab_changes,
        shows_stats: tab == HeroTab::Stats,
        shows_gear: tab == HeroTab::Gear,
        shows_skills: tab == HeroTab::Skills,
        shows_record: tab == HeroTab::Record,
    }
}

fn view_hero(window: HeroWindow) -> HeroViewModel {
    let Some(Chosen { hero, .. }) = window.find_chosen() else {
        return HeroViewModel::default();
    };
    HeroViewModel {
        name_key: format!("hero.{}", hero.name),
        title_key: format!("hero.{}.title", hero.name),
        latin_key: format!("hero.{}.latin", hero.name),
        quote_key: format!("hero.{}.quote", hero.name),
        path_key: format!("path.{}", hero.path),
        element_key: format!("element.{}", hero.element),
        element_seal: picture_of("seals", hero.element, ".png"),
        stars: star_items(hero.stars),
    }
}

fn view_hero_level(window: HeroWindow) -> HeroLevelViewModel {
    let Some(chosen) = window.find_chosen() else {
        return HeroLevelViewModel::default();
    };
    let (progress, training, hero) = (chosen.progress, chosen.training, chosen.hero);
    let refused = !training.can_level_up(hero);
    let added = if refused {
        progress.experience
    } else {
        (progress.experience + training.added_experience()).min(1.0)
    };
    HeroLevelViewModel {
        level: progress.level,
        max_level: hero.max_level,
        experience_fill: percent(progress.experience),
        added_fill: percent(added),
        stats: chosen.stat_items(),
        materials: training.materials,
        cost: training.materials_per_press,
        refused,
        level_ups: chosen.choice.level_ups,
    }
}

fn view_hero_gears(window: HeroWindow) -> HeroGearsViewModel {
    let Some(chosen) = window.find_chosen() else {
        return HeroGearsViewModel::default();
    };
    HeroGearsViewModel {
        gears: chosen.gear_items(),
        changes: window.choice.gear_changes,
    }
}

fn view_hero_gear(window: HeroWindow) -> HeroGearViewModel {
    let Some(Chosen { gear, found, .. }) = window.find_chosen() else {
        return HeroGearViewModel::default();
    };
    let holder = found.holder_of(gear.kind);
    let equipped = holder == Some(window.choice.hero as usize);
    HeroGearViewModel {
        name_key: format!("hero_gear.{}", gear.kind),
        note_key: format!("hero_gear.{}.note", gear.kind),
        picture: picture_of("cards", gear.kind, ".jpg"),
        stat_key: format!("stat.{}", gear.stat),
        stat: format!("+{}", value_text(gear.amount, gear.percent)),
        stars: star_items(gear.stars),
        equipped,
        taken_from_other: holder.is_some() && !equipped,
    }
}

fn view_hero_skills(window: HeroWindow) -> HeroSkillsViewModel {
    let Some(chosen) = window.find_chosen() else {
        return HeroSkillsViewModel::default();
    };
    HeroSkillsViewModel {
        skills: chosen.skill_items(),
        links: chosen.link_items(),
        points: chosen.hero.skill_points,
    }
}

fn view_hero_skill(window: HeroWindow) -> HeroSkillViewModel {
    let Some(Chosen { hero, skill, .. }) = window.find_chosen() else {
        return HeroSkillViewModel::default();
    };
    HeroSkillViewModel {
        name_key: format!("skill.{}", skill.name),
        note_key: format!("skill.{}.note", skill.name),
        icon: picture_of("icons", skill.icon, ".png"),
        level: format!("{} / {}", skill.level, skill.max_level),
        refused: !hero.can_learn(skill),
    }
}

fn view_hero_lines(window: HeroWindow) -> HeroLinesViewModel {
    let Some(Chosen { hero, .. }) = window.find_chosen() else {
        return HeroLinesViewModel::default();
    };
    let names = hero.lines.iter().map(|line| format!("line.{}", line.name));
    HeroLinesViewModel {
        lines: choice_items(names, window.choice.line),
    }
}

fn view_hero_line(window: HeroWindow) -> HeroLineViewModel {
    let Some(Chosen { hero, line, .. }) = window.find_chosen() else {
        return HeroLineViewModel::default();
    };
    HeroLineViewModel {
        text_key: format!("line.{}.{}", hero.name, line.name),
        shown_ratio: (window.progress.line_sec / line.read_sec.max(0.01)).min(1.0),
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.view_model(view_hero_list);
    types.view_model(view_hero_tabs);
    types.view_model(view_hero);
    types.view_model(view_hero_level);
    types.view_model(view_hero_gears);
    types.view_model(view_hero_gear);
    types.view_model(view_hero_skills);
    types.view_model(view_hero_skill);
    types.view_model(view_hero_lines);
    types.view_model(view_hero_line);
}
