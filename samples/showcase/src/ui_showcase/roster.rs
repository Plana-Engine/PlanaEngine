//! The character window. One hero at a time is shown with a tab for the values, the gear, the skills and the voice
//! lines. A hero is an entity, so a new one needs no code. `roster_view` makes what the window
//! shows, `roster_stage` moves the camera and the faces.

use std::ops::Deref;

use plana_core::angle::Degrees;
use plana_core::math::Vec2;
use plana_core::string_id::StringId;
use plana_core::ui_control::UiRowPlace;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::ui::{Actions, UiActions};
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::params::{Res, ResMut};
use plana_world::{Component, Reflect, Resource};

use super::ui_pages::{UiPages, turn_page};

pub(super) const MOST_STARS: u32 = 5;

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
    pub(super) fn find_skill(&self, name: StringId) -> Option<&HeroSkill> {
        self.skills.iter().find(|skill| skill.name == name)
    }
    pub(super) fn is_open(&self, skill: &HeroSkill) -> bool {
        let before = skill.after.and_then(|name| self.find_skill(name));
        before.is_none_or(|before| before.level > 0)
    }
    fn learn(&mut self, skill: usize) {
        if self.can_learn(&self.skills[skill]) {
            self.skill_points -= 1;
            self.skills[skill].level += 1;
        }
    }
    pub(super) fn can_learn(&self, skill: &HeroSkill) -> bool {
        self.skill_points > 0 && skill.level < skill.max_level && self.is_open(skill)
    }
}

impl Roster {
    pub(super) fn can_level_up(&self, hero: &Hero) -> bool {
        hero.level < hero.max_level && self.materials >= self.materials_per_press
    }
    pub(super) fn added_experience(&self) -> f32 {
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
pub(super) struct Carried<'a, H> {
    pub(super) heroes: Vec<H>,
    pub(super) gears: Vec<&'a HeroGear>,
}

impl<'a, H: Deref<Target = Hero>> Carried<'a, H> {
    /// `None` while something that the window shows is missing.
    pub(super) fn collect(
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

    pub(super) fn holder_of(&self, kind: StringId) -> Option<usize> {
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

pub fn register_types(types: &mut GameTypes) {
    types.component::<Roster>();
    types.component::<Hero>();
    types.component::<HeroGear>();
    types.resource::<RosterChoice>();
    types.ui_actions::<RosterAction>();
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::Gameplay, use_roster)
        .after(turn_page);
}
