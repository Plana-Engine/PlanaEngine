//! The ViewModel of the hero's level: the bar that follows the experience, the button that raises the level, and the stats.

use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::ui::{Actions, UiActions};
use plana_gameplay::view_text::percent;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::params::{Res, ResMut};
use plana_world::{Reflect, Resource, ViewModel};

use super::hero::{Hero, HeroGear, HeroTraining};
use super::hero_view_model::{HeroSelection, show_hero, value_text};

/// How fast the bar follows the experience, in levels
const BAR_FILL_PER_SEC: f32 = 1.5;

/// UI showcase: the experience bar of the character window
#[derive(Clone, Debug, PartialEq, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
pub struct HeroLevelBar {
    /// Of the hero that it was made for
    #[field(transient, read_only)]
    pub hero_changes: u32,
    /// Follows the level of the hero, once the bar has run to its end
    #[field(transient, read_only)]
    pub level: u32,
    /// Follows the experience of the hero
    #[field(transient, read_only)]
    pub experience: f32,
    #[field(transient, read_only)]
    pub level_ups: u32,
}

#[derive(Clone, Debug, UiActions)]
pub enum HeroLevelAction {
    LevelUp,
}

impl HeroLevelBar {
    /// The bar runs to its end and starts again for every level that was reached.
    fn follow(&mut self, hero: &Hero, step: f32) {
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

pub(super) fn level_up_hero(
    actions: Actions<HeroLevelAction>,
    time: Res<FixedTime>,
    selection: Res<HeroSelection>,
    mut bar: ResMut<HeroLevelBar>,
    mut trainings: Query<&mut HeroTraining>,
    mut heroes: Query<&mut Hero>,
) {
    let (Some(training), Some(hero)) = (trainings.first_mut(), selection.find(heroes.iter_mut()))
    else {
        return;
    };
    if selection.is_new_hero(&mut bar.hero_changes) {
        bar.level = hero.level;
        bar.experience = hero.experience;
    }
    for HeroLevelAction::LevelUp in actions.iter() {
        bar.level_ups += training.level_up(hero);
    }
    bar.follow(hero, BAR_FILL_PER_SEC * time.delta_sec);
}

/// UI showcase: a value with what the gear adds
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct HeroStatItem {
    pub name_key: String,
    pub value: String,
    pub bonus: String,
    pub raised: bool,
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

fn stat_items(hero: &Hero, level: u32, gears: &Query<&HeroGear>) -> Vec<HeroStatItem> {
    let levels = level.saturating_sub(1) as f32;
    let items = hero.stats.iter().map(|stat| {
        let held = gears.iter().filter(|gear| gear.kind == hero.gear);
        let raising = held.filter(|gear| gear.stat == stat.name);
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

fn hero_level_view_model(
    selection: Res<HeroSelection>,
    bar: Res<HeroLevelBar>,
    trainings: Query<&HeroTraining>,
    heroes: Query<&Hero>,
    gears: Query<&HeroGear>,
) -> HeroLevelViewModel {
    let (Some(training), Some(hero)) = (trainings.first(), selection.find(heroes.iter())) else {
        return HeroLevelViewModel::default();
    };
    let refused = !training.can_level_up(hero);
    let added = if refused {
        bar.experience
    } else {
        (bar.experience + training.added_experience()).min(1.0)
    };
    HeroLevelViewModel {
        level: bar.level,
        max_level: hero.max_level,
        experience_fill: percent(bar.experience),
        added_fill: percent(added),
        stats: stat_items(hero, bar.level, &gears),
        materials: training.materials,
        cost: training.materials_per_press,
        refused,
        level_ups: bar.level_ups,
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.resource::<HeroLevelBar>();
    types.ui_actions::<HeroLevelAction>();
    types.view_model(hero_level_view_model);
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::Gameplay, level_up_hero)
        .after(show_hero);
}
