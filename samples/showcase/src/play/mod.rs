//! What the levels that are played on foot share: the player, the states of a round, the goals, the HUD, the checkpoints
//! and the pause menu. A level is one of them when its scene holds the prefab `play/player_start`, which begins it in
//! `Playing`; every other level stays in `Viewing`, and none of these systems runs.

pub mod checkpoints;
pub mod goals;
pub mod goals_view_model;
pub mod hud;
pub mod interaction_prompt_view_model;
pub mod messages;
pub mod pause;

use plana_ai::navigation::components::{NavigationAgent, NavigationStopRequest};
use plana_core::NamedEnum;
use plana_core::asset_path::PrefabPath;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::game_state::GameStateChangeRequest;
use plana_gameplay::player_character_input::PlayerCharacters;
use plana_gameplay::player_spawn::PlayerSpawns;
use plana_world::entity::EntityId;
use plana_world::query::{Query, With};
use plana_world::system::SystemStage;
use plana_world::world::Entities;
use plana_world::world::params::{Messages, Sender};

use crate::input_action::{InputAction, InputAxis};
use crate::play::goals::PlayLevel;
use crate::play::messages::PlayerCaughtMessage;

#[derive(Clone, Copy, Debug, Default, PartialEq, NamedEnum)]
pub enum PlayState {
    /// A level that is only looked at, without a HUD.
    #[default]
    Viewing,
    Playing,
    /// After a short pause the last checkpoint loads, or the level starts again.
    Caught,
}

/// The scene's camera rides on the character or follows it.
fn spawn_players(mut spawns: PlayerSpawns, levels: Query<&PlayLevel>) {
    let own = levels.first().and_then(|level| level.character.clone());
    let character =
        own.unwrap_or_else(|| PrefabPath::new("game://prefabs/play/character.prefab.json"));
    for player in spawns.joining() {
        spawns.spawn_at_start(player, &character);
    }
}

fn end_round(caught: Messages<PlayerCaughtMessage>, mut changes: Sender<GameStateChangeRequest>) {
    if !caught.is_empty() {
        changes.send(GameStateChangeRequest::to(PlayState::Caught));
    }
}

fn stop_characters(
    entities: &Entities,
    agents: Query<EntityId, With<NavigationAgent>>,
    mut stops: Sender<NavigationStopRequest>,
) {
    for agent in &agents {
        let agent = entities.make_ref(agent);
        stops.send(NavigationStopRequest { agent });
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.states(PlayState::Viewing);
    messages::register_types(types);
    goals::register_types(types);
    goals_view_model::register_types(types);
    hud::register_types(types);
    interaction_prompt_view_model::register_types(types);
    checkpoints::register_types(types);
    pause::register_types(types);
}

pub fn add_systems(systems: &mut GameSystems) {
    systems.on_player_joined(spawn_players);
    let mut playing = systems.during_state(PlayState::Playing);
    playing.add(SystemStage::Input, control_characters);
    playing.add(SystemStage::Gameplay, end_round);
    let mut caught = systems.during_state(PlayState::Caught);
    caught.add(SystemStage::Input, look_around);
    systems.on_exit(PlayState::Playing, stop_characters);
    goals::add_systems(systems);
    checkpoints::add_systems(systems);
    pause::add_systems(systems);
}

/// What each button and stick does; the keys are in input_bindings.
pub fn control_characters(mut characters: PlayerCharacters) {
    for (input, mut character) in characters.iter_mut() {
        character.walk(input.axis_2d(InputAxis::Move));
        character.set_crouching(input.is_action_down(InputAction::Crouch));
        character.set_sprinting(input.is_action_down(InputAction::Sprint));
        if input.was_action_pressed(InputAction::Jump) {
            character.jump();
        }
        character.look_with(InputAxis::Look);
        character.interact_with(InputAction::Interact, InputAction::InteractNext);
    }
}

fn look_around(mut characters: PlayerCharacters) {
    for (_, mut character) in characters.iter_mut() {
        character.look_with(InputAxis::Look);
    }
}
