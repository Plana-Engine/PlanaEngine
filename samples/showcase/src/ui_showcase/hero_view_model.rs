//! The ViewModel of the character window: what is chosen in it, what its buttons do, and the values that it shows. The
//! buttons call the rules of the Model, `hero`.

use plana_core::NamedEnum;
use plana_core::angle::{Degrees, Radians};
use plana_core::math::Vec2;
use plana_core::string_id::StringId;
use plana_core::ui_control::UiRowPlace;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::ui::{Actions, UiActions};
use plana_gameplay::view_text::{percent, pixels};
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::params::{Res, ResMut};
use plana_world::{Reflect, Resource, SystemParam, ViewModel};

use super::hero::{Hero, HeroGear, HeroLine, HeroParty, HeroSkill, HeroTraining, MOST_STARS};
use super::hero_stage::{HeroStage, PAGE};
use super::ui_pages::{UiPages, turn_page};
use crate::choice_item::{ChoiceItem, choice_items};

/// How fast the bar follows the experience, in levels
const BAR_FILL_PER_SEC: f32 = 1.5;

/// In the order of the buttons
#[derive(Clone, Copy, Debug, Default, PartialEq, NamedEnum)]
pub enum HeroTab {
    #[default]
    Stats,
    Gear,
    Skills,
    Record,
}

impl HeroTab {
    /// Its text is the key hero_tab.<name>, and the `HeroCameraView` that goes with it has the same name.
    fn name(self) -> &'static str {
        match self {
            Self::Stats => "stats",
            Self::Gear => "gear",
            Self::Skills => "skills",
            Self::Record => "record",
        }
    }
}

/// UI showcase: what the player chose in the character window. The hero itself is chosen on the `HeroStage`
#[derive(Clone, Debug, PartialEq, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
pub struct HeroSelection {
    #[field(transient, read_only)]
    pub tab: HeroTab,
    #[field(transient, read_only)]
    pub skill: u32,
    #[field(transient, read_only)]
    pub gear: u32,
    #[field(transient, read_only)]
    pub line: u32,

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
pub struct HeroWindowAnimation {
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

impl HeroSelection {
    fn show_hero(
        &mut self,
        stage: &mut HeroStage,
        animation: &mut HeroWindowAnimation,
        found: &HeroParty<&mut Hero>,
        index: u32,
    ) {
        let hero = &found.heroes[index as usize];
        let held = found.gears.iter().position(|gear| gear.kind == hero.gear);
        stage.show(index);
        self.skill = 0;
        self.line = 0;
        self.gear = held.unwrap_or(0) as u32;
        *animation = HeroWindowAnimation {
            level: hero.level,
            experience: hero.experience,
            line_sec: 0.0,
        };
    }

    /// A prefab that changed while the game runs may have left fewer things to choose from.
    fn keep_choices(&mut self, stage: &mut HeroStage, found: &HeroParty<&mut Hero>) {
        let last = |count: usize| count.saturating_sub(1) as u32;
        stage.hero = stage.hero.min(last(found.heroes.len()));
        self.gear = self.gear.min(last(found.gears.len()));
        let hero = &found.heroes[stage.hero as usize];
        self.skill = self.skill.min(last(hero.skills.len()));
        self.line = self.line.min(last(hero.lines.len()));
    }

    fn apply(
        &mut self,
        stage: &mut HeroStage,
        animation: &mut HeroWindowAnimation,
        found: &mut HeroParty<&mut Hero>,
        training: &mut HeroTraining,
        action: &HeroAction,
    ) {
        let hero_count = found.heroes.len();
        let hero = &mut *found.heroes[stage.hero as usize];
        let is_in = |row: &UiRowPlace, count: usize| (row.item as usize) < count;
        match action {
            HeroAction::SelectHero(row) if is_in(row, hero_count) && row.item != stage.hero => {
                self.show_hero(stage, animation, found, row.item);
            }
            HeroAction::SelectTab(row) => {
                if let Some(&(_, tab)) = HeroTab::ALL.get(row.item as usize)
                    && tab != self.tab
                {
                    self.tab = tab;
                    self.tab_changes += 1;
                }
            }
            HeroAction::SelectGear(row) if is_in(row, found.gears.len()) => {
                self.gear = row.item;
            }
            HeroAction::SelectSkill(row) if is_in(row, hero.skills.len()) => {
                self.skill = row.item;
            }
            HeroAction::PlayLine(row) if is_in(row, hero.lines.len()) => {
                self.line = row.item;
                animation.line_sec = 0.0;
            }
            HeroAction::LevelUp => self.level_ups += training.level_up(hero),
            HeroAction::EquipGear => {
                let kind = found.gears[self.gear as usize].kind;
                if hero.gear != kind {
                    found.equip(stage.hero as usize, kind);
                    self.gear_changes += 1;
                }
            }
            HeroAction::LearnSkill => hero.learn(self.skill as usize),
            HeroAction::TurnHero(turn) => stage.turn = Degrees(*turn),
            _ => {}
        }
    }
}

impl HeroWindowAnimation {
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

pub(super) fn use_hero_buttons(
    actions: Actions<HeroAction>,
    time: Res<FixedTime>,
    pages: Res<UiPages>,
    mut trainings: Query<&mut HeroTraining>,
    mut heroes: Query<&mut Hero>,
    gears: Query<&HeroGear>,
    mut stage: ResMut<HeroStage>,
    mut selection: ResMut<HeroSelection>,
    mut animation: ResMut<HeroWindowAnimation>,
) {
    let (Some(training), Some(mut found)) = (
        trainings.first_mut(),
        HeroParty::collect(heroes.iter_mut(), gears.iter()),
    ) else {
        return;
    };
    if stage.hero_changes == 0 {
        selection.show_hero(&mut stage, &mut animation, &found, 0);
    }
    selection.keep_choices(&mut stage, &found);
    for action in actions.iter() {
        selection.apply(&mut stage, &mut animation, &mut found, training, &action);
    }

    let is_record_open = selection.tab == HeroTab::Record;
    stage.view = StringId::new(selection.tab.name());
    stage.line = is_record_open.then_some(selection.line);

    let hero = &*found.heroes[stage.hero as usize];
    animation.follow_experience(hero, BAR_FILL_PER_SEC * time.delta_sec);
    animation.line_sec = if pages.shows(PAGE) && is_record_open {
        animation.line_sec + time.delta_sec
    } else {
        0.0
    };
}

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
    /// On the stage
    pub turn: Degrees,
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

/// What the window reads: all that the choices name is there.
struct Chosen<'a> {
    stage: &'a HeroStage,
    selection: &'a HeroSelection,
    animation: &'a HeroWindowAnimation,
    training: &'a HeroTraining,
    found: HeroParty<'a, &'a Hero>,
    hero: &'a Hero,
    gear: &'a HeroGear,
    skill: &'a HeroSkill,
    line: &'a HeroLine,
}

impl<'a> Chosen<'a> {
    fn find(
        stage: &'a HeroStage,
        selection: &'a HeroSelection,
        animation: &'a HeroWindowAnimation,
        training: &'a HeroTraining,
        found: HeroParty<'a, &'a Hero>,
    ) -> Option<Self> {
        let hero = *found.heroes.get(stage.hero as usize)?;
        Some(Self {
            stage,
            selection,
            animation,
            training,
            hero,
            gear: found.gears.get(selection.gear as usize)?,
            skill: hero.skills.get(selection.skill as usize)?,
            line: hero.lines.get(selection.line as usize)?,
            found,
        })
    }

    fn hero_items(&self) -> Vec<HeroItem> {
        let heroes = (0..).zip(&self.found.heroes);
        let items = heroes.map(|(index, hero)| HeroItem {
            portrait: picture_of("heroes", hero.name, ".png"),
            name_key: format!("hero.{}", hero.name),
            selected: index == self.stage.hero,
            resting: index != self.stage.hero,
        });
        items.collect()
    }

    fn tab_items(&self) -> Vec<HeroTabItem> {
        let items = HeroTab::ALL.iter().map(|&(_, tab)| HeroTabItem {
            name_key: format!("hero_tab.{}", tab.name()),
            selected: tab == self.selection.tab,
            resting: tab != self.selection.tab,
        });
        items.collect()
    }

    fn stat_items(&self) -> Vec<HeroStatItem> {
        let levels = self.animation.level.saturating_sub(1) as f32;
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
                selected: index == self.selection.gear,
            }
        });
        items.collect()
    }

    fn skill_items(&self) -> Vec<HeroSkillItem> {
        let skills = (0..).zip(self.hero.skills.iter().zip(SKILL_PLACES));
        let items = skills.map(|(index, (skill, place))| HeroSkillItem {
            left: pixels(place.x),
            top: pixels(place.y),
            icon: picture_of("icons", skill.icon, ".svg"),
            level: format!("{}/{}", skill.level, skill.max_level),
            known: skill.level > 0,
            open: self.hero.is_open(skill),
            selected: index == self.selection.skill,
        });
        items.collect()
    }

    fn link_items(&self) -> Vec<HeroLinkItem> {
        let placed = || self.hero.skills.iter().zip(SKILL_PLACES);
        let links = placed().filter_map(|(skill, place)| {
            let (_, before) = placed().find(|(before, _)| Some(before.name) == skill.after)?;
            Some(link_between(before, place, skill.level > 0))
        });
        links.collect()
    }
}

/// Everything that the character window shows.
#[derive(SystemParam)]
struct ShownHeroes<'w> {
    trainings: Query<'w, &'static HeroTraining>,
    heroes: Query<'w, &'static Hero>,
    gears: Query<'w, &'static HeroGear>,
    stage: Res<'w, HeroStage>,
    selection: Res<'w, HeroSelection>,
    animation: Res<'w, HeroWindowAnimation>,
}
impl ShownHeroes<'_> {
    /// `None` before the first tick, and where a prefab that changed has left fewer things than were chosen.
    fn find_chosen(&self) -> Option<Chosen<'_>> {
        let found = HeroParty::collect(self.heroes.iter(), self.gears.iter())?;
        Chosen::find(
            &self.stage,
            &self.selection,
            &self.animation,
            self.trainings.first()?,
            found,
        )
    }
}

fn hero_list_view_model(window: ShownHeroes) -> HeroListViewModel {
    let Some(chosen) = window.find_chosen() else {
        return HeroListViewModel::default();
    };
    HeroListViewModel {
        heroes: chosen.hero_items(),
        changes: window.stage.hero_changes,
    }
}

fn hero_tabs_view_model(window: ShownHeroes) -> HeroTabsViewModel {
    let Some(chosen) = window.find_chosen() else {
        return HeroTabsViewModel::default();
    };
    let tab = window.selection.tab;
    HeroTabsViewModel {
        tabs: chosen.tab_items(),
        changes: window.selection.tab_changes,
        shows_stats: tab == HeroTab::Stats,
        shows_gear: tab == HeroTab::Gear,
        shows_skills: tab == HeroTab::Skills,
        shows_record: tab == HeroTab::Record,
    }
}

fn hero_view_model(window: ShownHeroes) -> HeroViewModel {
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
        turn: window.stage.turn,
    }
}

fn hero_level_view_model(window: ShownHeroes) -> HeroLevelViewModel {
    let Some(chosen) = window.find_chosen() else {
        return HeroLevelViewModel::default();
    };
    let (animation, training, hero) = (chosen.animation, chosen.training, chosen.hero);
    let refused = !training.can_level_up(hero);
    let added = if refused {
        animation.experience
    } else {
        (animation.experience + training.added_experience()).min(1.0)
    };
    HeroLevelViewModel {
        level: animation.level,
        max_level: hero.max_level,
        experience_fill: percent(animation.experience),
        added_fill: percent(added),
        stats: chosen.stat_items(),
        materials: training.materials,
        cost: training.materials_per_press,
        refused,
        level_ups: chosen.selection.level_ups,
    }
}

fn hero_gears_view_model(window: ShownHeroes) -> HeroGearsViewModel {
    let Some(chosen) = window.find_chosen() else {
        return HeroGearsViewModel::default();
    };
    HeroGearsViewModel {
        gears: chosen.gear_items(),
        changes: window.selection.gear_changes,
    }
}

fn hero_gear_view_model(window: ShownHeroes) -> HeroGearViewModel {
    let Some(Chosen { gear, found, .. }) = window.find_chosen() else {
        return HeroGearViewModel::default();
    };
    let holder = found.holder_of(gear.kind);
    let equipped = holder == Some(window.stage.hero as usize);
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

fn hero_skills_view_model(window: ShownHeroes) -> HeroSkillsViewModel {
    let Some(chosen) = window.find_chosen() else {
        return HeroSkillsViewModel::default();
    };
    HeroSkillsViewModel {
        skills: chosen.skill_items(),
        links: chosen.link_items(),
        points: chosen.hero.skill_points,
    }
}

fn hero_skill_view_model(window: ShownHeroes) -> HeroSkillViewModel {
    let Some(Chosen { hero, skill, .. }) = window.find_chosen() else {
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

fn hero_lines_view_model(window: ShownHeroes) -> HeroLinesViewModel {
    let Some(Chosen { hero, .. }) = window.find_chosen() else {
        return HeroLinesViewModel::default();
    };
    let names = hero.lines.iter().map(|line| format!("line.{}", line.name));
    HeroLinesViewModel {
        lines: choice_items(names, window.selection.line),
    }
}

fn hero_line_view_model(window: ShownHeroes) -> HeroLineViewModel {
    let Some(Chosen { hero, line, .. }) = window.find_chosen() else {
        return HeroLineViewModel::default();
    };
    HeroLineViewModel {
        text_key: format!("line.{}.{}", hero.name, line.name),
        shown_ratio: (window.animation.line_sec / line.read_sec.max(0.01)).min(1.0),
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.resource::<HeroSelection>();
    types.resource::<HeroWindowAnimation>();
    types.ui_actions::<HeroAction>();
    types.view_model(hero_list_view_model);
    types.view_model(hero_tabs_view_model);
    types.view_model(hero_view_model);
    types.view_model(hero_level_view_model);
    types.view_model(hero_gears_view_model);
    types.view_model(hero_gear_view_model);
    types.view_model(hero_skills_view_model);
    types.view_model(hero_skill_view_model);
    types.view_model(hero_lines_view_model);
    types.view_model(hero_line_view_model);
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::Gameplay, use_hero_buttons)
        .after(turn_page);
}
