use plana_core::asset_path::ScenePath;
use plana_core::string_id::StringId;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::game_state::{SceneLoadRequest, state_name};
use plana_gameplay::player::Players;
use plana_physics::components::SensorEnteredMessage;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::world::Entities;
use plana_world::world::params::{MessageWriter, Messages, Sender};
use plana_world::{Component, Reflect};

use crate::play::PlayState;
use crate::play::goals::ReachGoalRequest;
use crate::play::messages::ExitReachedMessage;

/// Showcase: a player character that comes into this entity's sensor goes on in another scene
#[derive(Clone, Debug, Reflect, Component)]
pub struct ExitZone {
    pub scene: Option<ScenePath>,
    /// Reached with it
    pub goal: StringId,
}

fn reach_exit(
    entities: &Entities,
    players: Players,
    entered: Messages<SensorEnteredMessage>,
    exits: Query<&ExitZone>,
    mut exits_reached: MessageWriter<ExitReachedMessage>,
    mut goals: Sender<ReachGoalRequest>,
    mut scenes: Sender<SceneLoadRequest>,
) {
    for SensorEnteredMessage { sensor, other } in entered.iter() {
        let exit = entities
            .resolve(sensor)
            .and_then(|sensor| exits.get(sensor));
        let is_player = entities
            .resolve(other)
            .is_some_and(|character| players.controlling(character).is_some());
        if let Some(exit) = exit
            && is_player
        {
            exits_reached.write(ExitReachedMessage { character: *other });
            goals.send(ReachGoalRequest { goal: exit.goal });
            scenes.send(SceneLoadRequest {
                path: exit.scene.clone(),
                next_state: Some(state_name(PlayState::Playing)),
            });
        }
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<ExitZone>();
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .during_state(PlayState::Playing)
        .add(SystemStage::Gameplay, reach_exit);
}
