//! What a level asks the player to try. The HUD lists the goals, so that whoever enters sees what the level shows, and
//! a playtest has played it to the end once all are reached.

use plana_core::asset_path::PrefabPath;
use plana_core::string_id::StringId;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::interaction::InteractionMessage;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::world::params::{Messages, Res, ResMut, Sender, Taker};
use plana_world::world::{Entities, Request};
use plana_world::{Component, Reflect, Resource, ViewModel};

use crate::play::PlayState;

/// Showcase: a level that is played on foot
#[derive(Clone, Debug, Reflect, Component)]
pub struct PlayLevel {
    /// Its texts are the keys level.<Name> and level.<Name>.note
    pub name: StringId,
    /// The text of each is the key goal.<name>
    pub goals: Vec<StringId>,
    /// Each key that the player picks up is a checkpoint
    pub saves_on_key: bool,
    /// Who the player is; unset is somebody seen through their own eyes
    pub character: Option<PrefabPath>,
    /// The menu key pauses the level under a menu; without it, it ends the level
    pub has_pause_menu: bool,
}

/// Showcase: using this entity reaches the goal
#[derive(Clone, Debug, Reflect, Component)]
pub struct GoalOnUse {
    pub goal: StringId,
}

/// Showcase: the player did what a goal of the level asks for
#[derive(Clone, Debug, Reflect)]
pub struct ReachGoalRequest {
    pub goal: StringId,
}
impl Request for ReachGoalRequest {}

impl ReachGoalRequest {
    pub fn of(goal: &str) -> Self {
        Self {
            goal: StringId::new(goal),
        }
    }
}

/// Showcase: the goals of the level that the player has reached
#[derive(Clone, Debug, PartialEq, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
pub struct Goals {
    pub reached: Vec<StringId>,
}

fn reach_goals_by_use(
    entities: &Entities,
    interactions: Messages<InteractionMessage>,
    used: Query<&GoalOnUse>,
    mut reached: Sender<ReachGoalRequest>,
) {
    for interaction in interactions.iter() {
        let target = entities.resolve(&interaction.target);
        if let Some(used) = target.and_then(|target| used.get(target)) {
            reached.send(ReachGoalRequest { goal: used.goal });
        }
    }
}

fn reach_goals(
    levels: Query<&PlayLevel>,
    mut requests: Taker<ReachGoalRequest>,
    mut goals: ResMut<Goals>,
) {
    let Some(level) = levels.first() else {
        return;
    };
    for request in requests.take() {
        if level.goals.contains(&request.goal) && !goals.reached.contains(&request.goal) {
            goals.reached.push(request.goal);
        }
    }
}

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

fn view_goals(levels: Query<&PlayLevel>, goals: Res<Goals>) -> GoalsViewModel {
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
    types.component::<PlayLevel>();
    types.component::<GoalOnUse>();
    types.request::<ReachGoalRequest>();
    types.resource::<Goals>();
    types.view_model(view_goals);
}

pub fn add_systems(systems: &mut GameSystems) {
    let mut playing = systems.during_state(PlayState::Playing);
    playing.add(SystemStage::Gameplay, reach_goals_by_use);
    playing.add(SystemStage::Gameplay, reach_goals);
}
