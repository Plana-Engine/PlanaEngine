//! What the character window shows. Its rules are in `roster`.

use plana_core::angle::{Degrees, Radians};
use plana_core::string_id::StringId;
use plana_gameplay::game::GameTypes;
use plana_gameplay::view_text::{percent, pixels};
use plana_world::query::Query;
use plana_world::world::params::Res;
use plana_world::{Reflect, SystemParam, ViewModel};

use super::roster::{
    Carried, Hero, HeroGear, HeroLine, HeroSkill, MOST_STARS, Roster, RosterChoice,
};
use crate::choice_item::{ChoiceItem, choice_items};

/// UI showcase: a hero in the list
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct RosterHeroItem {
    pub portrait: String,
    pub name_key: String,
    pub current: bool,
    pub other: bool,
}

/// UI showcase: a tab
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct RosterTabItem {
    pub name_key: String,
    pub current: bool,
    pub other: bool,
}

/// UI showcase: a value with what the gear adds
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct RosterStatItem {
    pub name_key: String,
    pub value: String,
    pub bonus: String,
    pub raised: bool,
}

/// UI showcase: a star
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct RosterStarItem {
    pub lit: bool,
}

/// UI showcase: a piece of gear in the list
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct RosterGearItem {
    pub name_key: String,
    pub picture: String,
    /// Picture of the hero that holds it
    pub holder: String,
    pub held: bool,
    pub current: bool,
}

/// UI showcase: a skill in the tree, as the screen places it
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct RosterSkillItem {
    pub left: String,
    pub top: String,
    pub icon: String,
    pub level: String,
    pub known: bool,
    pub open: bool,
    pub current: bool,
}

/// UI showcase: the line from a skill to the one that opens it
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct RosterLinkItem {
    pub left: String,
    pub top: String,
    pub width: String,
    pub turn: Degrees,
    pub lit: bool,
}

/// UI showcase: the heroes to choose from
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct RosterViewModel {
    pub heroes: Vec<RosterHeroItem>,
    /// Goes up with every change, to play a clip again
    pub changes: u32,
    pub turn: Degrees,
}

/// UI showcase: the tabs of the character window
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct HeroTabsViewModel {
    pub tabs: Vec<RosterTabItem>,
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
    pub stars: Vec<RosterStarItem>,
}

/// UI showcase: the level of the chosen hero and what the next one takes
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct HeroLevelViewModel {
    pub level: u32,
    pub max_level: u32,
    pub experience_fill: String,
    pub added_fill: String,
    pub stats: Vec<RosterStatItem>,
    pub materials: u32,
    pub cost: u32,
    pub refused: bool,
    /// Goes up with every level, to play a clip again
    pub level_ups: u32,
}

/// UI showcase: all gear
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct HeroGearsViewModel {
    pub gears: Vec<RosterGearItem>,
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
    pub stars: Vec<RosterStarItem>,
    pub equipped: bool,
    pub taken_from_other: bool,
}

/// UI showcase: the skill tree of the chosen hero
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct HeroSkillsViewModel {
    pub skills: Vec<RosterSkillItem>,
    pub links: Vec<RosterLinkItem>,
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

fn star_items(lit: u32) -> Vec<RosterStarItem> {
    (0..MOST_STARS)
        .map(|star| RosterStarItem { lit: star < lit })
        .collect()
}

fn link_between(from: &HeroSkill, to: &HeroSkill) -> RosterLinkItem {
    let way = to.place - from.place;
    let middle = (from.place + to.place) * 0.5;
    let length = way.length();
    RosterLinkItem {
        left: pixels(middle.x - length * 0.5),
        top: pixels(middle.y),
        width: pixels(length),
        turn: Radians(way.y.atan2(way.x)).into(),
        lit: to.level > 0,
    }
}

/// What the window reads: all that the choices name is there.
struct Chosen<'a> {
    choice: &'a RosterChoice,
    roster: &'a Roster,
    found: Carried<'a, &'a Hero>,
    hero: &'a Hero,
    gear: &'a HeroGear,
    skill: &'a HeroSkill,
    line: &'a HeroLine,
}

impl<'a> Chosen<'a> {
    fn find(
        choice: &'a RosterChoice,
        roster: &'a Roster,
        found: Carried<'a, &'a Hero>,
    ) -> Option<Self> {
        let hero = *found.heroes.get(choice.hero as usize)?;
        Some(Self {
            choice,
            roster,
            hero,
            gear: found.gears.get(choice.gear as usize)?,
            skill: hero.skills.get(choice.skill as usize)?,
            line: hero.lines.get(choice.line as usize)?,
            found,
        })
    }

    fn hero_items(&self) -> Vec<RosterHeroItem> {
        let heroes = (0..).zip(&self.found.heroes);
        let items = heroes.map(|(index, hero)| RosterHeroItem {
            portrait: picture_of("heroes", hero.name, ".png"),
            name_key: format!("hero.{}", hero.name),
            current: index == self.choice.hero,
            other: index != self.choice.hero,
        });
        items.collect()
    }

    fn tab_items(&self) -> Vec<RosterTabItem> {
        let tabs = (0..).zip(&self.roster.tabs);
        let items = tabs.map(|(index, tab)| RosterTabItem {
            name_key: format!("hero_tab.{tab}"),
            current: index == self.choice.tab,
            other: index != self.choice.tab,
        });
        items.collect()
    }

    fn stat_items(&self) -> Vec<RosterStatItem> {
        let levels = self.choice.level_shown.saturating_sub(1) as f32;
        let held = self.found.gears.iter();
        let held: Vec<_> = held.filter(|gear| gear.kind == self.hero.gear).collect();
        let items = self.hero.stats.iter().map(|stat| {
            let raising = held.iter().filter(|gear| gear.stat == stat.name);
            let bonus: f32 = raising.map(|gear| gear.amount).sum();
            let raised = bonus > 0.0;
            RosterStatItem {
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

    fn gear_items(&self) -> Vec<RosterGearItem> {
        let gears = (0..).zip(&self.found.gears);
        let items = gears.map(|(index, gear)| {
            let holder = self.found.holder_of(gear.kind);
            RosterGearItem {
                name_key: format!("hero_gear.{}", gear.kind),
                picture: picture_of("cards", gear.kind, ".jpg"),
                holder: holder.map_or_else(String::new, |holder| {
                    picture_of("heroes", self.found.heroes[holder].name, ".png")
                }),
                held: holder.is_some(),
                current: index == self.choice.gear,
            }
        });
        items.collect()
    }

    fn skill_items(&self) -> Vec<RosterSkillItem> {
        let skills = (0..).zip(&self.hero.skills);
        let items = skills.map(|(index, skill)| RosterSkillItem {
            left: pixels(skill.place.x),
            top: pixels(skill.place.y),
            icon: picture_of("icons", skill.icon, ".png"),
            level: format!("{}/{}", skill.level, skill.max_level),
            known: skill.level > 0,
            open: self.hero.is_open(skill),
            current: index == self.choice.skill,
        });
        items.collect()
    }

    fn link_items(&self) -> Vec<RosterLinkItem> {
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
    rosters: Query<'w, &'static Roster>,
    heroes: Query<'w, &'static Hero>,
    gears: Query<'w, &'static HeroGear>,
    choice: Res<'w, RosterChoice>,
}
impl HeroWindow<'_> {
    /// `None` before the first tick, and where a prefab that changed has left fewer things than were chosen.
    fn find_chosen(&self) -> Option<Chosen<'_>> {
        let found = Carried::collect(self.heroes.iter(), self.gears.iter())?;
        Chosen::find(&self.choice, self.rosters.first()?, found)
    }
}

fn view_roster(window: HeroWindow) -> RosterViewModel {
    let Some(chosen) = window.find_chosen() else {
        return RosterViewModel::default();
    };
    RosterViewModel {
        heroes: chosen.hero_items(),
        changes: window.choice.hero_changes,
        turn: window.choice.turn,
    }
}

fn view_hero_tabs(window: HeroWindow) -> HeroTabsViewModel {
    let Some(chosen) = window.find_chosen() else {
        return HeroTabsViewModel::default();
    };
    let tab = window.choice.tab_name.text();
    HeroTabsViewModel {
        tabs: chosen.tab_items(),
        changes: window.choice.tab_changes,
        shows_stats: tab == "stats",
        shows_gear: tab == "gear",
        shows_skills: tab == "skills",
        shows_record: window.choice.shows_record(),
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
    let (choice, roster, hero) = (chosen.choice, chosen.roster, chosen.hero);
    let refused = !roster.can_level_up(hero);
    let added = if refused {
        choice.experience_shown
    } else {
        (choice.experience_shown + roster.added_experience()).min(1.0)
    };
    HeroLevelViewModel {
        level: choice.level_shown,
        max_level: hero.max_level,
        experience_fill: percent(choice.experience_shown),
        added_fill: percent(added),
        stats: chosen.stat_items(),
        materials: roster.materials,
        cost: roster.materials_per_press,
        refused,
        level_ups: choice.level_ups,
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
        shown_ratio: (window.choice.line_sec / line.read_sec.max(0.01)).min(1.0),
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.view_model(view_roster);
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
