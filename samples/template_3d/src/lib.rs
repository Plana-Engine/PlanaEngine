//! The start of a new game: ground, sun and sky, one crate and a character to walk with in first person.

use plana_core::asset_path::PrefabPath;
use plana_gameplay::game::{Game, GameSystems, GameTypes};
use plana_gameplay::input_names::CharacterActions;
use plana_gameplay::player_character_input::apply_player_character_input;
use plana_gameplay::player_spawn::PlayerSpawns;
use plana_world::InputActions;
use plana_world::system::SystemStage;

pub struct Template3d;

plana_dylib::game_library!(Template3d);

impl Game for Template3d {
    fn name(&self) -> &'static str {
        "template_3d"
    }

    fn register_types(&self, types: &mut GameTypes) {
        types.input_actions(CharacterActions {
            crouch: Some(InputAction::Crouch),
            jump: Some(InputAction::Jump),
            sprint: Some(InputAction::Sprint),
            ..CharacterActions::default()
        });
    }

    fn add_systems(&self, systems: &mut GameSystems) {
        systems.on_player_joined(spawn_players);
        systems.add(SystemStage::Input, apply_player_character_input);
    }
}

/// What the player can do besides moving and looking around; the keys are in input_bindings.
#[derive(Clone, Copy, Debug, PartialEq, InputActions)]
pub enum InputAction {
    Crouch,
    Jump,
    Sprint,
}

fn spawn_players(mut spawns: PlayerSpawns) {
    let character = PrefabPath::new("game://prefabs/player_character.prefab.json");
    for player in spawns.joining() {
        spawns.spawn_at_start(player, &character);
    }
}
