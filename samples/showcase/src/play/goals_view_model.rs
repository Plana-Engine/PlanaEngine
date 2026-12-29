//! What a screen shows of the goals. The rules are in `goals`.

use plana_core::string_id::StringId;
use plana_gameplay::game::GameTypes;
use plana_world::query::Query;
use plana_world::world::params::Res;
use plana_world::{Reflect, ViewModel};

use crate::play::goals::{Goals, PlayLevel};

/// Showcase: a goal as the HUD lists it
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct GoalItem {
    pub text_key: String,
    pub open: bool,
    pub reached: bool,
}

/// Showcase: the open level and its goals
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct GoalsViewModel {
    pub title_key: String,
    pub note_key: String,
    pub items: Vec<GoalItem>,
    pub all_reached: bool,
}

fn goals_view_model(levels: Query<&PlayLevel>, goals: Res<Goals>) -> GoalsViewModel {
    let Some(level) = levels.first() else {
        return GoalsViewModel::default();
    };
    let is_reached = |goal: &StringId| goals.reached.contains(goal);
    let items = level.goals.iter().map(|goal| GoalItem {
        text_key: format!("goal.{goal}"),
        open: !is_reached(goal),
        reached: is_reached(goal),
    });
    GoalsViewModel {
        title_key: format!("level.{}", level.name),
        note_key: format!("level.{}.note", level.name),
        items: items.collect(),
        all_reached: level.goals.iter().all(is_reached),
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.view_model(goals_view_model);
}
