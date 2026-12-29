//! A mannequin that walks, sprints, crouches and jumps through a small level, with a camera that follows it.

use plana_core::asset_path::PrefabPath;
use plana_gameplay::game::{Game, GameSystems, GameTypes};
use plana_gameplay::input_names::CharacterActions;
use plana_gameplay::player::Players;
use plana_gameplay::player_character_input::apply_player_character_input;
use plana_gameplay::player_spawn::PlayerSpawns;
use plana_world::components::Transform;
use plana_world::entity::EntityId;
use plana_world::query::{Query, With};
use plana_world::system::SystemStage;
use plana_world::world::Commands;
use plana_world::{Component, InputActions, Reflect};

pub struct ThirdPersonSample;

plana_dylib::game_library!(ThirdPersonSample);

impl Game for ThirdPersonSample {
    fn name(&self) -> &'static str {
        "third_person_sample"
    }

    fn register_types(&self, types: &mut GameTypes) {
        types.input_actions(CharacterActions {
            crouch: Some(InputAction::Crouch),
            jump: Some(InputAction::Jump),
            sprint: Some(InputAction::Sprint),
            ..CharacterActions::default()
        });
        types.component::<FallRespawn>();
        types.component::<FallRespawnPending>();
    }

    fn add_systems(&self, systems: &mut GameSystems) {
        systems.on_player_joined(spawn_players);
        systems.add(SystemStage::Input, despawn_fallen_characters);
        systems.add(SystemStage::Input, apply_player_character_input);
        systems.add(SystemStage::PrePhysics, respawn_fallen_players);
    }
}

/// What the player can do besides moving and looking around; the keys are in input_bindings.
#[derive(Clone, Copy, Debug, PartialEq, InputActions)]
pub enum InputAction {
    Crouch,
    Jump,
    Sprint,
}

/// Third-person sample: a player's character below min_height_m (off the level) starts again at a PlayerStart
#[derive(Clone, Debug, Reflect, Component)]
pub struct FallRespawn {
    #[field(default = -20.0)]
    pub min_height_m: f64,
}

/// Third-person sample: a player whose fallen character was despawned gets a new one at a PlayerStart
#[derive(Clone, Debug, Reflect, Component)]
pub struct FallRespawnPending {}

fn mannequin() -> PrefabPath {
    PrefabPath::new("game://prefabs/player_mannequin.prefab.json")
}

fn spawn_players(mut spawns: PlayerSpawns) {
    for player in spawns.joining() {
        spawns.spawn_at_start(player, &mannequin());
    }
}

fn despawn_fallen_characters(
    players: Players,
    characters: Query<(&FallRespawn, &Transform)>,
    commands: Commands<(FallRespawnPending,)>,
) {
    for (entity, player) in players.iter() {
        let Some(character) = players.controlled_by(player) else {
            continue;
        };
        let has_fallen =
            |(fall, place): (&FallRespawn, &Transform)| place.position.y < fall.min_height_m;
        if characters.get(character).is_some_and(has_fallen) {
            commands.despawn(character);
            commands.insert(entity, FallRespawnPending {});
        }
    }
}

fn respawn_fallen_players(
    mut spawns: PlayerSpawns,
    fallen: Query<EntityId, With<FallRespawnPending>>,
    commands: Commands<(FallRespawnPending,)>,
) {
    for player in &fallen {
        spawns.spawn_at_start(player, &mannequin());
        commands.remove::<FallRespawnPending, _>(player);
    }
}
