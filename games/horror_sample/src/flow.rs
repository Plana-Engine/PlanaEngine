//! The scene opens on the title until a player presses "interact". The round then runs until the chaser catches the
//! player (`Caught`: after a short pause the last checkpoint loads, or the round starts again) or the player reaches
//! the exit zone past the loading-dock door (`Escaped`: back to the title once the ending ends or is skipped).

use plana_ai::navigation::components::{NavigationAgent, NavigationStopRequest};
use plana_core::NamedEnum;
use plana_core::math::Vec2;
use plana_core::string_id::StringId;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::game_state::{GameStateChangeRequest, SceneLoadRequest, state_name};
use plana_gameplay::player::{PlayerInputs, Players};
use plana_gameplay::ui::UiActionMessage;
use plana_physics::character::CharacterMoveInput;
use plana_physics::components::SensorEnteredMessage;
use plana_world::entity::EntityId;
use plana_world::query::{Query, With};
use plana_world::system::SystemStage;
use plana_world::world::Entities;
use plana_world::world::params::{MessageWriter, Messages, Res, Sender};
use plana_world::{Component, Reflect};

use crate::messages::{PlayerCaughtMessage, PlayerEscapedMessage};

#[derive(Clone, Copy, Debug, Default, PartialEq, NamedEnum)]
pub enum HorrorState {
    #[default]
    Title,
    Playing,
    Caught,
    Escaped,
}

/// Horror sample escape area: a player character that comes into this entity's sensor escapes
#[derive(Clone, Debug, Reflect, Component)]
pub struct ExitZone {}

/// Sent by the escaped screen (game://ui/escaped.ui.json) when the ending video ends or the player skips it.
const ENDING_DONE: &str = "horror.ending_done";

fn reach_exit(
    entities: &Entities,
    players: Players,
    entered: Messages<SensorEnteredMessage>,
    exits: Query<&ExitZone>,
    mut escapes: MessageWriter<PlayerEscapedMessage>,
) {
    for SensorEnteredMessage { sensor, other } in entered.iter() {
        let is_exit = entities
            .resolve(sensor)
            .is_some_and(|sensor| exits.get(sensor).is_some());
        let is_player = entities
            .resolve(other)
            .is_some_and(|character| players.controlling(character).is_some());
        if is_exit && is_player {
            escapes.write(PlayerEscapedMessage { character: *other });
        }
    }
}

fn end_round(
    caught: Messages<PlayerCaughtMessage>,
    escaped: Messages<PlayerEscapedMessage>,
    mut changes: Sender<GameStateChangeRequest>,
) {
    if !caught.is_empty() {
        changes.send(GameStateChangeRequest::to(HorrorState::Caught));
    } else if !escaped.is_empty() {
        changes.send(GameStateChangeRequest::to(HorrorState::Escaped));
    }
}

fn stop_characters(
    entities: &Entities,
    mut moves: Query<&mut CharacterMoveInput>,
    agents: Query<EntityId, With<NavigationAgent>>,
    mut stops: Sender<NavigationStopRequest>,
) {
    for character in &mut moves {
        character.move_input = Vec2::ZERO;
    }
    for agent in &agents {
        let agent = entities.make_ref(agent);
        stops.send(NavigationStopRequest { agent });
    }
}

/// Whether any player pressed the input action this tick.
pub(crate) fn is_pressed(players: &Players, inputs: &PlayerInputs, action: &str) -> bool {
    let action = StringId::new(action);
    players
        .iter()
        .any(|(_, player)| inputs.for_player(player).was_action_pressed(action))
}

fn start_round(
    players: Players,
    inputs: Res<PlayerInputs>,
    mut changes: Sender<GameStateChangeRequest>,
) {
    if is_pressed(&players, &inputs, "interact") {
        changes.send(GameStateChangeRequest::to(HorrorState::Playing));
    }
}

fn return_to_title(actions: Messages<UiActionMessage>, mut loads: Sender<SceneLoadRequest>) {
    if actions
        .iter()
        .any(|message| message.action.text() == ENDING_DONE)
    {
        loads.send(SceneLoadRequest {
            next_state: Some(state_name(HorrorState::Title)),
            ..SceneLoadRequest::default()
        });
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.states(HorrorState::Title);
    types.component::<ExitZone>();
    types.ui_action(ENDING_DONE);
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::Gameplay, reach_exit)
        .only_in(HorrorState::Playing);
    systems
        .add(SystemStage::Gameplay, end_round)
        .only_in(HorrorState::Playing);
    systems.on_exit(HorrorState::Playing, stop_characters);
    systems
        .add(SystemStage::Input, start_round)
        .only_in(HorrorState::Title);
    systems
        .add(SystemStage::Gameplay, return_to_title)
        .only_in(HorrorState::Escaped);
}
