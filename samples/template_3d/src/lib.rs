//! The start of a new game: ground, sun and sky, one crate and a character to walk with in first person.

use plana_core::asset_path::PrefabPath;
use plana_gameplay::game::{Game, GameSystems, GameTypes};
use plana_gameplay::player_character_input::PlayerCharacters;
use plana_gameplay::player_spawn::PlayerSpawns;
use plana_world::system::SystemStage;
use plana_world::{InputActions, InputAxes};

pub struct Template3d;

plana_dylib::game_library!(Template3d);

impl Game for Template3d {
    fn name(&self) -> &'static str {
        "template_3d"
    }

    fn register_types(&self, types: &mut GameTypes) {
        types.input_actions::<InputAction>();
        types.input_axes::<InputAxis>();
    }

    fn add_systems(&self, systems: &mut GameSystems) {
        systems.on_player_joined(spawn_players);
        systems.add(SystemStage::Input, control_characters);
    }
}

/// What the player can do by a button; the keys are in input_bindings.
#[derive(Clone, Copy, Debug, PartialEq, InputActions)]
pub enum InputAction {
    Crouch,
    Jump,
    Sprint,
}

/// The sticks and the mouse.
#[derive(Clone, Copy, Debug, PartialEq, InputAxes)]
pub enum InputAxis {
    Look,
    Move,
}

fn spawn_players(mut spawns: PlayerSpawns) {
    let character = PrefabPath::new("game://prefabs/player_character.prefab.json");
    for player in spawns.joining() {
        spawns.spawn_at_start(player, &character);
    }
}

/// What each button and stick does; the keys are in input_bindings.
fn control_characters(mut characters: PlayerCharacters) {
    for (input, mut character) in characters.iter_mut() {
        character.walk(input.axis_2d(InputAxis::Move));
        character.set_crouching(input.is_action_down(InputAction::Crouch));
        character.set_sprinting(input.is_action_down(InputAction::Sprint));
        if input.was_action_pressed(InputAction::Jump) {
            character.jump();
        }
        character.look_with(InputAxis::Look);
    }
}
