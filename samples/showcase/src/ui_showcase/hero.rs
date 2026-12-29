//! The character window. One hero at a time is shown with a tab for the values, the gear, the skills and the voice
//! lines. A hero is an entity, so a new one needs no code. `hero_view` makes what the window
//! shows, `hero_stage` moves the camera and the faces.

use std::ops::Deref;

use plana_core::NamedEnum;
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

pub(super) const PAGE: &str = "character";
pub(super) const MOST_STARS: u32 = 5;

/// In the order of the buttons
#[derive(Clone, Copy, Debug, Default, PartialEq, NamedEnum)]
pub enum HeroTab {
    #[default]
    Stats,
    Gear,
    Skills,
    Record,
}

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
pub struct HeroTraining {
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
pub struct HeroChoice {
    #[field(transient, read_only)]
    pub hero: u32,
    #[field(transient, read_only)]
    pub tab: HeroTab,
    #[field(transient, read_only)]
    pub skill: u32,
    #[field(transient, read_only)]
    pub gear: u32,
    #[field(transient, read_only)]
    pub line: u32,
    /// Of the hero on the stage
    #[field(transient, read_only)]
    pub turn: Degrees,

    #[field(transient, read_only)]
    pub hero_changes: u32,
    #[field(transient, read_only)]
    pub tab_changes: u32,
    #[field(transient, read_only)]
    pub level_ups: u32,
    #[field(transient, read_only)]
    pub gear_changes: u32,
}

/// UI showcase: what runs on by itself in the character window
#[derive(Clone, Debug, PartialEq, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
pub struct HeroProgress {
    /// Follows the level of the hero, once the bar has run to its end
    #[field(transient, read_only)]
    pub level: u32,
    /// Follows the experience of the hero
    #[field(transient, read_only)]
    pub experience: f32,
    /// For how long the voice line has been read
    #[field(transient, read_only)]
    pub line_sec: f32,
}

/// What the player does in the character window.
#[derive(Clone, Debug, UiActions)]
pub enum HeroAction {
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

impl HeroTraining {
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

impl HeroChoice {
    fn show_hero(&mut self, progress: &mut HeroProgress, found: &Carried<&mut Hero>, index: u32) {
        let hero = &found.heroes[index as usize];
        let held = found.gears.iter().position(|gear| gear.kind == hero.gear);
        self.hero = index;
        self.skill = 0;
        self.line = 0;
        self.turn = Degrees(0.0);
        self.gear = held.unwrap_or(0) as u32;
        self.hero_changes += 1;
        *progress = HeroProgress {
            level: hero.level,
            experience: hero.experience,
            line_sec: 0.0,
        };
    }

    /// A prefab that changed while the game runs may have left fewer things to choose from.
    fn keep_choices(&mut self, found: &Carried<&mut Hero>) {
        let last = |count: usize| count.saturating_sub(1) as u32;
        self.hero = self.hero.min(last(found.heroes.len()));
        self.gear = self.gear.min(last(found.gears.len()));
        let hero = &found.heroes[self.hero as usize];
        self.skill = self.skill.min(last(hero.skills.len()));
        self.line = self.line.min(last(hero.lines.len()));
    }

    fn apply(
        &mut self,
        progress: &mut HeroProgress,
        found: &mut Carried<&mut Hero>,
        training: &mut HeroTraining,
        action: &HeroAction,
    ) {
        let hero_count = found.heroes.len();
        let hero = &mut *found.heroes[self.hero as usize];
        let is_in = |row: &UiRowPlace, count: usize| (row.item as usize) < count;
        match action {
            HeroAction::SelectHero(row) if is_in(row, hero_count) && row.item != self.hero => {
                self.show_hero(progress, found, row.item);
            }
            HeroAction::SelectTab(row) => {
                if let Some(&(_, tab)) = HeroTab::ALL.get(row.item as usize)
                    && tab != self.tab
                {
                    self.tab = tab;
                    self.tab_changes += 1;
                }
            }
            HeroAction::SelectGear(row) if is_in(row, found.gears.len()) => self.gear = row.item,
            HeroAction::SelectSkill(row) if is_in(row, hero.skills.len()) => {
                self.skill = row.item;
            }
            HeroAction::PlayLine(row) if is_in(row, hero.lines.len()) => {
                self.line = row.item;
                progress.line_sec = 0.0;
            }
            HeroAction::LevelUp => self.level_ups += training.level_up(hero),
            HeroAction::EquipGear => {
                let kind = found.gears[self.gear as usize].kind;
                if hero.gear != kind {
                    found.equip(self.hero as usize, kind);
                    self.gear_changes += 1;
                }
            }
            HeroAction::LearnSkill => hero.learn(self.skill as usize),
            HeroAction::TurnHero(turn) => self.turn = Degrees(*turn),
            _ => {}
        }
    }
}

impl HeroProgress {
    /// The bar runs to its end and starts again for every level that was reached.
    fn follow_experience(&mut self, hero: &Hero, step: f32) {
        let is_level_reached = hero.level > self.level;
        let goal = if is_level_reached {
            1.0
        } else {
            hero.experience
        };
        self.experience = (self.experience + step).min(goal);
        if is_level_reached && self.experience >= 1.0 {
            self.experience = 0.0;
            self.level += 1;
        }
    }
}

pub(super) fn use_heroes(
    actions: Actions<HeroAction>,
    time: Res<FixedTime>,
    pages: Res<UiPages>,
    mut trainings: Query<&mut HeroTraining>,
    mut heroes: Query<&mut Hero>,
    gears: Query<&HeroGear>,
    mut choice: ResMut<HeroChoice>,
    mut progress: ResMut<HeroProgress>,
) {
    let (Some(training), Some(mut found)) = (
        trainings.first_mut(),
        Carried::collect(heroes.iter_mut(), gears.iter()),
    ) else {
        return;
    };
    if choice.hero_changes == 0 {
        choice.show_hero(&mut progress, &found, 0);
    }
    choice.keep_choices(&found);
    for action in actions.iter() {
        choice.apply(&mut progress, &mut found, training, &action);
    }

    let hero = &*found.heroes[choice.hero as usize];
    progress.follow_experience(hero, training.fill_per_sec * time.delta_sec);
    progress.line_sec = if pages.shows(PAGE) && choice.tab == HeroTab::Record {
        progress.line_sec + time.delta_sec
    } else {
        0.0
    };
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<HeroTraining>();
    types.component::<Hero>();
    types.component::<HeroGear>();
    types.resource::<HeroChoice>();
    types.resource::<HeroProgress>();
    types.ui_actions::<HeroAction>();
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::Gameplay, use_heroes)
        .after(turn_page);
}
