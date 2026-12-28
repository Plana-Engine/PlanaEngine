//! What the levels that are played on foot share: the player, the states of a round, the goals, the HUD and the
//! checkpoints. A level is one of them when its scene holds the prefab `play/player_start`, which begins it in
//! `Playing`; every other level stays in `Viewing`, and none of these systems runs.

pub mod checkpoints;
pub mod goals;
pub mod hud;
pub mod messages;

use plana_ai::navigation::components::{NavigationAgent, NavigationStopRequest};
use plana_core::NamedEnum;
use plana_core::asset_path::PrefabPath;
use plana_core::math::Vec2;
use plana_core::string_id::StringId;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::game_state::{GameQuitRequest, GameStateChangeRequest};
use plana_gameplay::player::{PlayerInputs, Players};
use plana_gameplay::player_character_input::apply_player_character_input;
use plana_gameplay::player_spawn::PlayerSpawns;
use plana_physics::character::CharacterMoveInput;
use plana_world::entity::EntityId;
use plana_world::query::{Query, With};
use plana_world::system::SystemStage;
use plana_world::world::Entities;
use plana_world::world::params::{Messages, Res, Sender};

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
        own.unwrap_or_else(|| PrefabPath::from_text("game://prefabs/play/character.prefab.json"));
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

fn quit_from_play(players: Players, inputs: Res<PlayerInputs>, mut quits: Sender<GameQuitRequest>) {
    let menu = StringId::new("menu");
    if players
        .iter()
        .any(|(_, player)| inputs.for_player(player).was_action_pressed(menu))
    {
        quits.send(GameQuitRequest {});
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.states(PlayState::Viewing);
    messages::register_types(types);
    goals::register_types(types);
    hud::register_types(types);
    checkpoints::register_types(types);
}

pub fn add_systems(systems: &mut GameSystems) {
    systems.on_player_joined(spawn_players);
    systems
        .add(SystemStage::Input, apply_player_character_input)
        .only_in(PlayState::Playing);
    systems
        .add(SystemStage::Gameplay, end_round)
        .only_in(PlayState::Playing);
    systems.on_exit(PlayState::Playing, stop_characters);
    systems
        .add(SystemStage::Input, quit_from_play)
        .only_in(PlayState::Playing);
    goals::add_systems(systems);
    hud::add_systems(systems);
    checkpoints::add_systems(systems);
}
