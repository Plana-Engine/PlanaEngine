//! The character window. One hero at a time is shown with a tab for the values, the gear, the skills and the voice
//! lines. A hero is an entity, so a new one needs no code. `roster_stage` moves the camera and the faces.

use std::ops::Deref;

use crate::choice_item::{ChoiceItem, choice_items};

use plana_core::angle::{Degrees, Radians};
use plana_core::math::Vec2;
use plana_core::string_id::StringId;
use plana_core::ui_control::UiRowPlace;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::ui::{Actions, UiActions};
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::params::{Res, ResMut};
use plana_world::{Component, Reflect, Resource, SystemParam, ViewModel};

use super::percent;
use super::ui_pages::{UiPages, turn_page};

const MOST_STARS: u32 = 5;

/// UI showcase: a value of a hero
#[derive(Clone, Debug, Reflect)]
pub struct HeroStat {
    /// Its text is the key stat.<Name>, its picture icons/<Name>
    pub name: StringId,
    pub base: f32,
    pub per_level: f32,
    pub percent: bool,
}

/// UI showcase: a skill in the tree
#[derive(Clone, Debug, Reflect)]
pub struct HeroSkill {
    /// Its texts are the keys skill.<Name> and skill.<Name>.note
    pub name: StringId,
    /// Picture icons/<Icon>
    pub icon: StringId,
    /// The skill that has to be learned first
    pub after: Option<StringId>,
    /// Middle of its button in the tree, in pixels
    pub place: Vec2,
    pub level: u32,
    #[field(default = 1)]
    pub max_level: u32,
}

/// UI showcase: a voice line and the face that goes with it
#[derive(Clone, Debug, Reflect)]
pub struct HeroLine {
    /// Its title is the key line.<Name>, its text line.<hero>.<Name>
    pub name: StringId,
    /// Until the whole text is shown
    #[field(default = 3.0)]
    pub read_sec: f32,
    pub happy: f32,
    pub relaxed: f32,
    pub sad: f32,
    pub surprised: f32,
}

/// UI showcase: a hero of the character window
#[derive(Clone, Debug, Reflect, Component)]
pub struct Hero {
    /// Place in the list, from 0
    pub order: u32,
    /// Its texts are the keys hero.<Name> and hero.<Name>.title, its picture heroes/<Name>
    pub name: StringId,
    /// Its text is the key path.<Path>, its picture icons/<Path>
    pub path: StringId,
    /// Its text is the key element.<Element>, its picture icons/<Element>
    pub element: StringId,
    #[field(default = MOST_STARS)]
    pub stars: u32,
    #[field(default = 1)]
    pub level: u32,
    #[field(default = 1)]
    pub max_level: u32,
    /// Of what the next level takes, 0 to 1
    pub experience: f32,
    pub stats: Vec<HeroStat>,
    pub skill_points: u32,
    pub skills: Vec<HeroSkill>,
    /// The Kind of the HeroGear it holds
    pub gear: StringId,
    pub lines: Vec<HeroLine>,
}

/// UI showcase: gear that a hero can hold
#[derive(Clone, Debug, Reflect, Component)]
pub struct HeroGear {
    pub order: u32,
    /// Its texts are the keys hero_gear.<Kind> and hero_gear.<Kind>.note, its picture cards/<Kind>
    pub kind: StringId,
    #[field(default = 3)]
    pub stars: u32,
    /// The value it raises
    pub stat: StringId,
    /// Added to that value
    pub amount: f32,
    pub percent: bool,
}

/// UI showcase: what all heroes of the character window share
#[derive(Clone, Debug, Reflect, Component)]
pub struct Roster {
    /// stats, gear, skills or record, in the order of the buttons
    pub tabs: Vec<StringId>,
    /// For levels
    pub materials: u32,
    #[field(default = 1)]
    pub materials_per_press: u32,
    /// Of a level
    #[field(default = 0.1)]
    pub experience_per_material: f32,
    /// How fast the bar follows the experience
    #[field(default = 1.5)]
    pub fill_per_sec: f32,
}

/// UI showcase: what the player chose in the character window
#[derive(Clone, Debug, PartialEq, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
pub struct RosterChoice {
    /// The character window is the page on the screen
    #[field(transient, read_only)]
    pub open: bool,
    #[field(transient, read_only)]
    pub hero: u32,
    #[field(transient, read_only)]
    pub tab: u32,
    #[field(transient, read_only)]
    pub tab_name: StringId,
    #[field(transient, read_only)]
    pub skill: u32,
    #[field(transient, read_only)]
    pub gear: u32,
    #[field(transient, read_only)]
    pub line: u32,
    #[field(transient, read_only)]
    pub line_sec: f32,
    /// Of the hero on the stage
    #[field(transient, read_only)]
    pub turn: Degrees,
    /// Follows the level of the hero, once the bar has run to its end
    #[field(transient, read_only)]
    pub level_shown: u32,
    /// Follows the experience of the hero
    #[field(transient, read_only)]
    pub experience_shown: f32,

    #[field(transient, read_only)]
    pub hero_changes: u32,
    #[field(transient, read_only)]
    pub tab_changes: u32,
    #[field(transient, read_only)]
    pub level_ups: u32,
    #[field(transient, read_only)]
    pub gear_changes: u32,
}

/// What the player does in the character window.
#[derive(Clone, Debug, UiActions)]
pub enum RosterAction {
    SelectHero(UiRowPlace),
    SelectTab(UiRowPlace),
    LevelUp,
    SelectGear(UiRowPlace),
    EquipGear,
    SelectSkill(UiRowPlace),
    LearnSkill,
    PlayLine(UiRowPlace),
    /// In degrees
    TurnHero(f32),
}

impl Hero {
    fn find_skill(&self, name: StringId) -> Option<&HeroSkill> {
        self.skills.iter().find(|skill| skill.name == name)
    }
    fn is_open(&self, skill: &HeroSkill) -> bool {
        let before = skill.after.and_then(|name| self.find_skill(name));
        before.is_none_or(|before| before.level > 0)
    }
    fn learn(&mut self, skill: usize) {
        if self.can_learn(&self.skills[skill]) {
            self.skill_points -= 1;
            self.skills[skill].level += 1;
        }
    }
    fn can_learn(&self, skill: &HeroSkill) -> bool {
        self.skill_points > 0 && skill.level < skill.max_level && self.is_open(skill)
    }
}

impl Roster {
    fn can_level_up(&self, hero: &Hero) -> bool {
        hero.level < hero.max_level && self.materials >= self.materials_per_press
    }
    fn added_experience(&self) -> f32 {
        self.experience_per_material * self.materials_per_press as f32
    }

    /// How many levels the hero went up.
    fn level_up(&mut self, hero: &mut Hero) -> u32 {
        if !self.can_level_up(hero) {
            return 0;
        }
        self.materials -= self.materials_per_press;
        hero.experience += self.added_experience();
        let before = hero.level;
        while hero.experience >= 1.0 && hero.level < hero.max_level {
            hero.experience -= 1.0;
            hero.level += 1;
        }
        if hero.level == hero.max_level {
            hero.experience = 0.0;
        }
        hero.level - before
    }
}

/// The heroes and the gear in the order of the lists. `H` is `&Hero` or `&mut Hero`.
struct Carried<'a, H> {
    heroes: Vec<H>,
    gears: Vec<&'a HeroGear>,
}

impl<'a, H: Deref<Target = Hero>> Carried<'a, H> {
    /// `None` while something that the window shows is missing.
    fn collect(
        heroes: impl Iterator<Item = H>,
        gears: impl Iterator<Item = &'a HeroGear>,
    ) -> Option<Self> {
        let mut heroes: Vec<_> = heroes.collect();
        let mut gears: Vec<_> = gears.collect();
        heroes.sort_by_key(|hero| hero.order);
        gears.sort_by_key(|gear| gear.order);
        let is_complete = !heroes.is_empty()
            && !gears.is_empty()
            && heroes
                .iter()
                .all(|hero| !hero.skills.is_empty() && !hero.lines.is_empty());
        is_complete.then_some(Self { heroes, gears })
    }

    fn holder_of(&self, kind: StringId) -> Option<usize> {
        self.heroes.iter().position(|hero| hero.gear == kind)
    }
}

impl Carried<'_, &mut Hero> {
    /// Gear that another hero holds changes places with the gear of this one, so nobody is left without any.
    fn equip(&mut self, hero: usize, kind: StringId) {
        let before = std::mem::replace(&mut self.heroes[hero].gear, kind);
        let others = self.heroes.iter_mut().enumerate();
        let holder = others
            .filter(|&(other, _)| other != hero)
            .find(|(_, other)| other.gear == kind);
        if let Some((_, holder)) = holder {
            holder.gear = before;
        }
    }
}

impl RosterChoice {
    pub fn shows_record(&self) -> bool {
        self.tab_name.text() == "record"
    }

    fn show_hero(&mut self, found: &Carried<&mut Hero>, index: u32) {
        let hero = &found.heroes[index as usize];
        let held = found.gears.iter().position(|gear| gear.kind == hero.gear);
        self.hero = index;
        self.skill = 0;
        self.line = 0;
        self.line_sec = 0.0;
        self.turn = Degrees(0.0);
        self.gear = held.unwrap_or(0) as u32;
        self.level_shown = hero.level;
        self.experience_shown = hero.experience;
        self.hero_changes += 1;
    }

    /// A prefab that changed while the game runs may have left fewer things to choose from.
    fn keep_choices(&mut self, found: &Carried<&mut Hero>, roster: &Roster) {
        let last = |count: usize| count.saturating_sub(1) as u32;
        self.hero = self.hero.min(last(found.heroes.len()));
        self.tab = self.tab.min(last(roster.tabs.len()));
        self.gear = self.gear.min(last(found.gears.len()));
        let hero = &found.heroes[self.hero as usize];
        self.skill = self.skill.min(last(hero.skills.len()));
        self.line = self.line.min(last(hero.lines.len()));
    }

    fn apply(
        &mut self,
        found: &mut Carried<&mut Hero>,
        roster: &mut Roster,
        action: &RosterAction,
    ) {
        let hero_count = found.heroes.len();
        let hero = &mut *found.heroes[self.hero as usize];
        let is_in = |row: &UiRowPlace, count: usize| (row.item as usize) < count;
        match action {
            RosterAction::SelectHero(row) if is_in(row, hero_count) && row.item != self.hero => {
                self.show_hero(found, row.item);
            }
            RosterAction::SelectTab(row)
                if is_in(row, roster.tabs.len()) && row.item != self.tab =>
            {
                self.tab = row.item;
                self.line_sec = 0.0;
                self.tab_changes += 1;
            }
            RosterAction::SelectGear(row) if is_in(row, found.gears.len()) => self.gear = row.item,
            RosterAction::SelectSkill(row) if is_in(row, hero.skills.len()) => {
                self.skill = row.item;
            }
            RosterAction::PlayLine(row) if is_in(row, hero.lines.len()) => {
                self.line = row.item;
                self.line_sec = 0.0;
            }
            RosterAction::LevelUp => self.level_ups += roster.level_up(hero),
            RosterAction::EquipGear => {
                let kind = found.gears[self.gear as usize].kind;
                if hero.gear != kind {
                    found.equip(self.hero as usize, kind);
                    self.gear_changes += 1;
                }
            }
            RosterAction::LearnSkill => hero.learn(self.skill as usize),
            RosterAction::TurnHero(turn) => self.turn = Degrees(*turn),
            _ => {}
        }
    }

    /// The bar runs to its end and starts again for every level that was reached.
    fn follow_experience(&mut self, hero: &Hero, step: f32) {
        let is_level_reached = hero.level > self.level_shown;
        let goal = if is_level_reached {
            1.0
        } else {
            hero.experience
        };
        self.experience_shown = (self.experience_shown + step).min(goal);
        if is_level_reached && self.experience_shown >= 1.0 {
            self.experience_shown = 0.0;
            self.level_shown += 1;
        }
    }
}

pub(super) fn use_roster(
    actions: Actions<RosterAction>,
    time: Res<FixedTime>,
    pages: Res<UiPages>,
    mut rosters: Query<&mut Roster>,
    mut heroes: Query<&mut Hero>,
    gears: Query<&HeroGear>,
    mut choice: ResMut<RosterChoice>,
) {
    let (Some(roster), Some(mut found)) = (
        rosters.first_mut(),
        Carried::collect(heroes.iter_mut(), gears.iter()),
    ) else {
        return;
    };
    if roster.tabs.is_empty() {
        return;
    }
    if choice.hero_changes == 0 {
        choice.show_hero(&found, 0);
    }
    choice.keep_choices(&found, roster);
    for action in actions.iter() {
        choice.apply(&mut found, roster, &action);
    }

    let hero = &*found.heroes[choice.hero as usize];
    choice.follow_experience(hero, roster.fill_per_sec * time.delta_sec);
    choice.tab_name = roster.tabs[choice.tab as usize];
    choice.open = pages.shows("character");
    choice.line_sec = if choice.open && choice.shows_record() {
        choice.line_sec + time.delta_sec
    } else {
        0.0
    };
}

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
        left: format!("{:.1}px", middle.x - length * 0.5),
        top: format!("{:.1}px", middle.y),
        width: format!("{length:.1}px"),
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
            left: format!("{:.1}px", skill.place.x),
            top: format!("{:.1}px", skill.place.y),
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
    types.component::<Roster>();
    types.component::<Hero>();
    types.component::<HeroGear>();
    types.resource::<RosterChoice>();
    types.ui_actions::<RosterAction>();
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

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::Gameplay, use_roster)
        .after(turn_page);
}
