//! The ViewModel of the character window: which hero and tab are chosen, and who the hero is. What is in the tabs has
//! ViewModels of its own: `hero_level_view_model`, `hero_gear_view_model`, `hero_skill_view_model`, `hero_line_view_model`.

use std::ops::Deref;

use plana_core::NamedEnum;
use plana_core::angle::Degrees;
use plana_core::string_id::StringId;
use plana_core::ui_control::UiRowPlace;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::ui::{Actions, UiActions};
use plana_world::entity::EntityId;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::world::Entities;
use plana_world::world::params::{Res, ResMut};
use plana_world::{Reflect, Resource, ViewModel};

use super::hero::{Hero, HeroPose, MOST_STARS, in_order, pose_heroes};
use super::hero_camera::HeroCamera;
use super::ui_pages::{UiPages, turn_page};

const PAGE: &str = "character";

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

/// UI showcase: what the player chose in the character window
#[derive(Clone, Debug, PartialEq, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
pub struct HeroSelection {
    #[field(transient, read_only)]
    pub hero: u32,
    #[field(transient, read_only)]
    pub tab: HeroTab,
    /// 0 before there is a hero
    #[field(transient, read_only)]
    pub hero_changes: u32,
    #[field(transient, read_only)]
    pub tab_changes: u32,
}

/// What the player does in the character window.
#[derive(Clone, Debug, UiActions)]
pub enum HeroAction {
    SelectHero(UiRowPlace),
    SelectTab(UiRowPlace),
    /// In degrees
    TurnHero(f32),
}

impl HeroSelection {
    /// The chosen hero. `H` is `&Hero` or `&mut Hero`.
    pub(super) fn find<H: Deref<Target = Hero>>(
        &self,
        heroes: impl Iterator<Item = H>,
    ) -> Option<H> {
        in_order(heroes).into_iter().nth(self.hero as usize)
    }

    /// Whether another hero was chosen since `seen_changes`, which it brings up to date.
    pub(super) fn is_new_hero(&self, seen_changes: &mut u32) -> bool {
        std::mem::replace(seen_changes, self.hero_changes) != self.hero_changes
    }
}

/// Shows the chosen hero and films it for the open tab.
pub(super) fn show_hero(
    actions: Actions<HeroAction>,
    entities: &Entities,
    pages: Res<UiPages>,
    mut selection: ResMut<HeroSelection>,
    mut heroes: Query<(EntityId, &Hero, &mut HeroPose)>,
    mut cameras: Query<&mut HeroCamera>,
) {
    let mut heroes: Vec<_> = heroes.iter_mut().collect();
    heroes.sort_by_key(|(_, hero, _)| hero.order);
    if heroes.is_empty() {
        return;
    }
    selection.hero = selection.hero.min(heroes.len() as u32 - 1);
    selection.hero_changes = selection.hero_changes.max(1);
    for action in actions.iter() {
        match action {
            HeroAction::SelectHero(row)
                if (row.item as usize) < heroes.len() && row.item != selection.hero =>
            {
                selection.hero = row.item;
                selection.hero_changes += 1;
            }
            HeroAction::SelectTab(row) => {
                if let Some(&(_, tab)) = HeroTab::ALL.get(row.item as usize)
                    && tab != selection.tab
                {
                    selection.tab = tab;
                    selection.tab_changes += 1;
                }
            }
            HeroAction::TurnHero(turn) => heroes[selection.hero as usize].2.turn = Degrees(turn),
            HeroAction::SelectHero(_) => {}
        }
    }

    for (index, (entity, _, pose)) in (0..).zip(heroes) {
        let chosen = index == selection.hero;
        pose.shown = chosen && pages.shows(PAGE);
        if !chosen {
            pose.turn = Degrees(0.0);
        } else if let Some(camera) = cameras.first_mut() {
            camera.target = Some(entities.make_ref(entity));
            camera.view = StringId::new(selection.tab.name());
        }
    }
}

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

/// UI showcase: a star
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct HeroStarItem {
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

pub(super) fn picture_of(folder: &str, name: StringId, extension: &str) -> String {
    format!("game://ui/ui_showcase/{folder}/{name}{extension}")
}

pub(super) fn value_text(value: f32, is_percent: bool) -> String {
    if is_percent {
        format!("{value:.1}%")
    } else {
        format!("{value:.0}")
    }
}

pub(super) fn star_items(lit: u32) -> Vec<HeroStarItem> {
    (0..MOST_STARS)
        .map(|star| HeroStarItem { lit: star < lit })
        .collect()
}

fn hero_list_view_model(selection: Res<HeroSelection>, heroes: Query<&Hero>) -> HeroListViewModel {
    let heroes = (0..).zip(in_order(heroes.iter()));
    let heroes = heroes.map(|(index, hero)| HeroItem {
        portrait: picture_of("heroes", hero.name, ".png"),
        name_key: format!("hero.{}", hero.name),
        selected: index == selection.hero,
        resting: index != selection.hero,
    });
    HeroListViewModel {
        heroes: heroes.collect(),
        changes: selection.hero_changes,
    }
}

fn hero_tabs_view_model(selection: Res<HeroSelection>) -> HeroTabsViewModel {
    let tabs = HeroTab::ALL.iter().map(|&(_, tab)| HeroTabItem {
        name_key: format!("hero_tab.{}", tab.name()),
        selected: tab == selection.tab,
        resting: tab != selection.tab,
    });
    HeroTabsViewModel {
        tabs: tabs.collect(),
        changes: selection.tab_changes,
        shows_stats: selection.tab == HeroTab::Stats,
        shows_gear: selection.tab == HeroTab::Gear,
        shows_skills: selection.tab == HeroTab::Skills,
        shows_record: selection.tab == HeroTab::Record,
    }
}

fn hero_view_model(
    selection: Res<HeroSelection>,
    heroes: Query<&Hero>,
    poses: Query<&HeroPose>,
) -> HeroViewModel {
    let Some(hero) = selection.find(heroes.iter()) else {
        return HeroViewModel::default();
    };
    let mut poses = poses.iter();
    let shown = poses.find(|pose| pose.shown);
    HeroViewModel {
        name_key: format!("hero.{}", hero.name),
        title_key: format!("hero.{}.title", hero.name),
        latin_key: format!("hero.{}.latin", hero.name),
        quote_key: format!("hero.{}.quote", hero.name),
        path_key: format!("path.{}", hero.path),
        element_key: format!("element.{}", hero.element),
        element_seal: picture_of("seals", hero.element, ".png"),
        stars: star_items(hero.stars),
        turn: shown.map_or(Degrees(0.0), |pose| pose.turn),
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.resource::<HeroSelection>();
    types.ui_actions::<HeroAction>();
    types.view_model(hero_list_view_model);
    types.view_model(hero_tabs_view_model);
    types.view_model(hero_view_model);
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::Gameplay, show_hero)
        .after(turn_page)
        .before(pose_heroes);
}
