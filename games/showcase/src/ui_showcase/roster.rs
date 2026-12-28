//! The character window. One hero at a time is shown with a tab for the values, the gear, the skills and the voice
//! lines. A hero is an entity, so a new one needs no code. `roster_stage` moves the camera and the faces.

use plana_core::angle::{Degrees, Radians};
use plana_core::math::Vec2;
use plana_core::string_id::StringId;
use plana_core::ui_control::UiControlValue;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::ui::UiActionMessage;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::params::{Messages, Res, ResMut};
use plana_world::{Component, Reflect};

use super::percent;
use super::ui_pages::{UiPages, turn_page};

const SELECT_HERO: &str = "ui_showcase.select_hero";
const SELECT_TAB: &str = "ui_showcase.select_hero_tab";
const LEVEL_UP: &str = "ui_showcase.level_hero_up";
const SELECT_GEAR: &str = "ui_showcase.select_hero_gear";
const EQUIP_GEAR: &str = "ui_showcase.equip_hero_gear";
const SELECT_SKILL: &str = "ui_showcase.select_hero_skill";
const LEARN_SKILL: &str = "ui_showcase.learn_hero_skill";
const PLAY_LINE: &str = "ui_showcase.play_hero_line";
const TURN_HERO: &str = "ui_showcase.turn_hero";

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

/// What the screens bind.
pub mod shown {
    use plana_core::angle::Degrees;
    use plana_core::string_id::StringId;
    use plana_world::{Reflect, Resource};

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

    /// UI showcase: a voice line in the list
    #[derive(Clone, Debug, PartialEq, Reflect)]
    pub struct RosterLineItem {
        pub name_key: String,
        pub current: bool,
    }

    /// UI showcase: the hero that the character window shows
    #[derive(Clone, Debug, PartialEq, Reflect, Resource)]
    #[resource(on_scene_load = Reset)]
    pub struct Roster {
        /// The character window is the page on the screen
        #[field(transient, read_only)]
        pub open: bool,
        #[field(transient, read_only)]
        pub hero: u32,
        #[field(transient, read_only)]
        pub tab: u32,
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

        #[field(transient, read_only)]
        pub tab_name: StringId,
        #[field(transient, read_only)]
        pub shows_stats: bool,
        #[field(transient, read_only)]
        pub shows_gear: bool,
        #[field(transient, read_only)]
        pub shows_skills: bool,
        #[field(transient, read_only)]
        pub shows_record: bool,
        #[field(transient, read_only)]
        pub heroes: Vec<RosterHeroItem>,
        #[field(transient, read_only)]
        pub tabs: Vec<RosterTabItem>,

        #[field(transient, read_only)]
        pub name_key: String,
        #[field(transient, read_only)]
        pub title_key: String,
        #[field(transient, read_only)]
        pub latin_key: String,
        #[field(transient, read_only)]
        pub quote_key: String,
        #[field(transient, read_only)]
        pub path_key: String,
        #[field(transient, read_only)]
        pub element_key: String,
        #[field(transient, read_only)]
        pub element_seal: String,
        #[field(transient, read_only)]
        pub stars: Vec<RosterStarItem>,
        #[field(transient, read_only)]
        pub level: u32,
        #[field(transient, read_only)]
        pub max_level: u32,
        /// Follows the experience of the hero
        #[field(transient, read_only)]
        pub experience_shown: f32,
        #[field(transient, read_only)]
        pub experience_fill: String,
        #[field(transient, read_only)]
        pub added_fill: String,
        #[field(transient, read_only)]
        pub stats: Vec<RosterStatItem>,
        #[field(transient, read_only)]
        pub materials: u32,
        #[field(transient, read_only)]
        pub cost: u32,
        #[field(transient, read_only)]
        pub level_up_refused: bool,

        #[field(transient, read_only)]
        pub gears: Vec<RosterGearItem>,
        #[field(transient, read_only)]
        pub gear_name_key: String,
        #[field(transient, read_only)]
        pub gear_note_key: String,
        #[field(transient, read_only)]
        pub gear_picture: String,
        #[field(transient, read_only)]
        pub gear_stat_key: String,
        #[field(transient, read_only)]
        pub gear_stat: String,
        #[field(transient, read_only)]
        pub gear_stars: Vec<RosterStarItem>,
        #[field(transient, read_only)]
        pub gear_equipped: bool,
        #[field(transient, read_only)]
        pub gear_taken_from_other: bool,

        #[field(transient, read_only)]
        pub skills: Vec<RosterSkillItem>,
        #[field(transient, read_only)]
        pub links: Vec<RosterLinkItem>,
        #[field(transient, read_only)]
        pub skill_name_key: String,
        #[field(transient, read_only)]
        pub skill_note_key: String,
        #[field(transient, read_only)]
        pub skill_icon: String,
        #[field(transient, read_only)]
        pub skill_level: String,
        #[field(transient, read_only)]
        pub skill_points: u32,
        #[field(transient, read_only)]
        pub learn_refused: bool,

        #[field(transient, read_only)]
        pub lines: Vec<RosterLineItem>,
        #[field(transient, read_only)]
        pub line_key: String,
        /// How much of the text is shown
        #[field(transient, read_only)]
        pub line_ratio: f32,

        #[field(transient, read_only)]
        pub hero_changes: u32,
        #[field(transient, read_only)]
        pub tab_changes: u32,
        #[field(transient, read_only)]
        pub level_ups: u32,
        #[field(transient, read_only)]
        pub learned: u32,
        #[field(transient, read_only)]
        pub gear_changes: u32,
    }
}

impl Hero {
    fn find_skill(&self, name: StringId) -> Option<&HeroSkill> {
        self.skills.iter().find(|skill| skill.name == name)
    }
    fn is_open(&self, skill: &HeroSkill) -> bool {
        let before = skill.after.and_then(|name| self.find_skill(name));
        before.is_none_or(|before| before.level > 0)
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

/// The heroes and the gear in the order of the lists.
struct Carried<'a> {
    heroes: Vec<&'a mut Hero>,
    gears: Vec<&'a HeroGear>,
}

impl<'a> Carried<'a> {
    /// `None` while something that the window shows is missing.
    fn collect(heroes: &'a mut Query<&mut Hero>, gears: &'a Query<&HeroGear>) -> Option<Self> {
        let mut heroes: Vec<_> = heroes.iter_mut().collect();
        let mut gears: Vec<_> = gears.iter().collect();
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

fn star_items(lit: u32) -> Vec<shown::RosterStarItem> {
    (0..MOST_STARS)
        .map(|star| shown::RosterStarItem { lit: star < lit })
        .collect()
}

fn link_between(from: &HeroSkill, to: &HeroSkill) -> shown::RosterLinkItem {
    let way = to.place - from.place;
    let middle = (from.place + to.place) * 0.5;
    let length = way.length();
    shown::RosterLinkItem {
        left: format!("{:.1}px", middle.x - length * 0.5),
        top: format!("{:.1}px", middle.y),
        width: format!("{length:.1}px"),
        turn: Radians(way.y.atan2(way.x)).into(),
        lit: to.level > 0,
    }
}

impl shown::Roster {
    fn show_hero(&mut self, found: &Carried, index: u32) {
        let hero = &found.heroes[index as usize];
        let held = found.gears.iter().position(|gear| gear.kind == hero.gear);
        self.hero = index;
        self.skill = 0;
        self.line = 0;
        self.line_sec = 0.0;
        self.turn = Degrees(0.0);
        self.gear = held.unwrap_or(0) as u32;
        self.level = hero.level;
        self.experience_shown = hero.experience;
        self.hero_changes += 1;
    }

    /// A prefab that changed while the game runs may have left fewer things to choose from.
    fn keep_choices(&mut self, found: &Carried, roster: &Roster) {
        let last = |count: usize| count.saturating_sub(1) as u32;
        self.hero = self.hero.min(last(found.heroes.len()));
        self.tab = self.tab.min(last(roster.tabs.len()));
        self.gear = self.gear.min(last(found.gears.len()));
        let hero = &found.heroes[self.hero as usize];
        self.skill = self.skill.min(last(hero.skills.len()));
        self.line = self.line.min(last(hero.lines.len()));
    }

    fn choose_item(&mut self, found: &Carried, roster: &Roster, action: &str, item: u32) {
        let hero = &found.heroes[self.hero as usize];
        let is_in = |count: usize| (item as usize) < count;
        match action {
            SELECT_HERO if is_in(found.heroes.len()) && item != self.hero => {
                self.show_hero(found, item);
            }
            SELECT_TAB if is_in(roster.tabs.len()) && item != self.tab => {
                self.tab = item;
                self.line_sec = 0.0;
                self.tab_changes += 1;
            }
            SELECT_GEAR if is_in(found.gears.len()) => self.gear = item,
            SELECT_SKILL if is_in(hero.skills.len()) => self.skill = item,
            PLAY_LINE if is_in(hero.lines.len()) => {
                self.line = item;
                self.line_sec = 0.0;
            }
            _ => {}
        }
    }

    fn learn(&mut self, hero: &mut Hero) {
        let skill = self.skill as usize;
        if hero.can_learn(&hero.skills[skill]) {
            hero.skill_points -= 1;
            hero.skills[skill].level += 1;
            self.learned += 1;
        }
    }

    fn apply_action(
        &mut self,
        found: &mut Carried,
        roster: &mut Roster,
        message: &UiActionMessage,
    ) {
        let hero = self.hero as usize;
        match (message.action.text(), message.value, message.row) {
            (LEVEL_UP, ..) => self.level_ups += roster.level_up(found.heroes[hero]),
            (EQUIP_GEAR, ..) => {
                let kind = found.gears[self.gear as usize].kind;
                if found.heroes[hero].gear != kind {
                    found.equip(hero, kind);
                    self.gear_changes += 1;
                }
            }
            (LEARN_SKILL, ..) => self.learn(found.heroes[hero]),
            (TURN_HERO, UiControlValue::Slider(turn), _) => self.turn = Degrees(turn),
            (action, _, Some(row)) => self.choose_item(found, roster, action, row.item),
            _ => {}
        }
    }

    /// The bar runs to its end and starts again for every level that was reached.
    fn follow_experience(&mut self, hero: &Hero, step: f32) {
        let is_level_reached = hero.level > self.level;
        let goal = if is_level_reached {
            1.0
        } else {
            hero.experience
        };
        self.experience_shown = (self.experience_shown + step).min(goal);
        if is_level_reached && self.experience_shown >= 1.0 {
            self.experience_shown = 0.0;
            self.level += 1;
        }
    }

    fn describe_lists(&mut self, found: &Carried, roster: &Roster) {
        let heroes = (0..).zip(&found.heroes);
        self.heroes = heroes
            .map(|(index, hero)| shown::RosterHeroItem {
                portrait: picture_of("heroes", hero.name, ".png"),
                name_key: format!("hero.{}", hero.name),
                current: index == self.hero,
                other: index != self.hero,
            })
            .collect();
        let tabs = (0..).zip(&roster.tabs);
        self.tabs = tabs
            .map(|(index, tab)| shown::RosterTabItem {
                name_key: format!("hero_tab.{tab}"),
                current: index == self.tab,
                other: index != self.tab,
            })
            .collect();
        self.tab_name = roster.tabs[self.tab as usize];
        let tab = self.tab_name.text();
        self.shows_stats = tab == "stats";
        self.shows_gear = tab == "gear";
        self.shows_skills = tab == "skills";
        self.shows_record = tab == "record";
    }

    fn describe_hero(&mut self, found: &Carried, roster: &Roster) {
        let hero = &*found.heroes[self.hero as usize];
        self.name_key = format!("hero.{}", hero.name);
        self.title_key = format!("hero.{}.title", hero.name);
        self.latin_key = format!("hero.{}.latin", hero.name);
        self.quote_key = format!("hero.{}.quote", hero.name);
        self.path_key = format!("path.{}", hero.path);
        self.element_key = format!("element.{}", hero.element);
        self.element_seal = picture_of("seals", hero.element, ".png");
        self.stars = star_items(hero.stars);
        self.max_level = hero.max_level;
        self.experience_fill = percent(self.experience_shown);
        self.level_up_refused = !roster.can_level_up(hero);
        self.added_fill = percent(if self.level_up_refused {
            self.experience_shown
        } else {
            (self.experience_shown + roster.added_experience()).min(1.0)
        });
        self.materials = roster.materials;
        self.cost = roster.materials_per_press;
        let levels = self.level.saturating_sub(1) as f32;
        let stats = hero.stats.iter().map(|stat| {
            let raising = found
                .gears
                .iter()
                .filter(|gear| gear.kind == hero.gear && gear.stat == stat.name);
            let bonus: f32 = raising.map(|gear| gear.amount).sum();
            let raised = bonus > 0.0;
            shown::RosterStatItem {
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
        self.stats = stats.collect();
    }

    fn describe_gear(&mut self, found: &Carried) {
        let gears = (0..).zip(&found.gears);
        self.gears = gears
            .map(|(index, gear)| {
                let holder = found.holder_of(gear.kind);
                shown::RosterGearItem {
                    name_key: format!("hero_gear.{}", gear.kind),
                    picture: picture_of("cards", gear.kind, ".jpg"),
                    holder: holder.map_or_else(String::new, |holder| {
                        picture_of("heroes", found.heroes[holder].name, ".png")
                    }),
                    held: holder.is_some(),
                    current: index == self.gear,
                }
            })
            .collect();
        let chosen = found.gears[self.gear as usize];
        let holder = found.holder_of(chosen.kind);
        self.gear_name_key = format!("hero_gear.{}", chosen.kind);
        self.gear_note_key = format!("hero_gear.{}.note", chosen.kind);
        self.gear_picture = picture_of("cards", chosen.kind, ".jpg");
        self.gear_stat_key = format!("stat.{}", chosen.stat);
        self.gear_stat = format!("+{}", value_text(chosen.amount, chosen.percent));
        self.gear_stars = star_items(chosen.stars);
        self.gear_equipped = holder == Some(self.hero as usize);
        self.gear_taken_from_other = holder.is_some() && !self.gear_equipped;
    }

    fn describe_skills(&mut self, hero: &Hero) {
        let skills = (0..).zip(&hero.skills);
        self.skills = skills
            .map(|(index, skill)| shown::RosterSkillItem {
                left: format!("{:.1}px", skill.place.x),
                top: format!("{:.1}px", skill.place.y),
                icon: picture_of("icons", skill.icon, ".png"),
                level: format!("{}/{}", skill.level, skill.max_level),
                known: skill.level > 0,
                open: hero.is_open(skill),
                current: index == self.skill,
            })
            .collect();
        let links = hero.skills.iter().filter_map(|skill| {
            let before = hero.find_skill(skill.after?)?;
            Some(link_between(before, skill))
        });
        self.links = links.collect();
        let chosen = &hero.skills[self.skill as usize];
        self.skill_name_key = format!("skill.{}", chosen.name);
        self.skill_note_key = format!("skill.{}.note", chosen.name);
        self.skill_icon = picture_of("icons", chosen.icon, ".png");
        self.skill_level = format!("{} / {}", chosen.level, chosen.max_level);
        self.skill_points = hero.skill_points;
        self.learn_refused = !hero.can_learn(chosen);
    }

    fn describe_lines(&mut self, hero: &Hero) {
        let lines = (0..).zip(&hero.lines);
        self.lines = lines
            .map(|(index, line)| shown::RosterLineItem {
                name_key: format!("line.{}", line.name),
                current: index == self.line,
            })
            .collect();
        let chosen = &hero.lines[self.line as usize];
        self.line_key = format!("line.{}.{}", hero.name, chosen.name);
        self.line_ratio = (self.line_sec / chosen.read_sec.max(0.01)).min(1.0);
    }
}

pub(super) fn update_roster(
    actions: Messages<UiActionMessage>,
    time: Res<FixedTime>,
    pages: Res<UiPages>,
    mut rosters: Query<&mut Roster>,
    mut heroes: Query<&mut Hero>,
    gears: Query<&HeroGear>,
    mut shown: ResMut<shown::Roster>,
) {
    let (Some(roster), Some(mut found)) =
        (rosters.first_mut(), Carried::collect(&mut heroes, &gears))
    else {
        return;
    };
    if roster.tabs.is_empty() {
        return;
    }
    if shown.hero_changes == 0 {
        shown.show_hero(&found, 0);
    }
    shown.keep_choices(&found, roster);
    for message in actions.iter() {
        shown.apply_action(&mut found, roster, message);
    }

    let hero = &*found.heroes[shown.hero as usize];
    shown.follow_experience(hero, roster.fill_per_sec * time.delta_sec);
    shown.describe_lists(&found, roster);
    shown.open = pages.shows("character");
    shown.line_sec = if shown.open && shown.shows_record {
        shown.line_sec + time.delta_sec
    } else {
        0.0
    };
    shown.describe_hero(&found, roster);
    shown.describe_gear(&found);
    shown.describe_skills(hero);
    shown.describe_lines(hero);
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<Roster>();
    types.component::<Hero>();
    types.component::<HeroGear>();
    types.resource::<shown::Roster>();
    for action in [
        SELECT_HERO,
        SELECT_TAB,
        LEVEL_UP,
        SELECT_GEAR,
        EQUIP_GEAR,
        SELECT_SKILL,
        LEARN_SKILL,
        PLAY_LINE,
        TURN_HERO,
    ] {
        types.ui_action(action);
    }
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::Gameplay, update_roster)
        .after(turn_page);
}
