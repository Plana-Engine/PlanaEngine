//! The start of a new game: ground, sun and sky, one crate and a character to walk with in first person.

mod pause;
mod pause_view_model;

use plana_core::NamedEnum;
use plana_core::asset_path::PrefabPath;
use plana_gameplay::game::{Game, GameSystems, GameTypes};
use plana_gameplay::player_character_input::PlayerCharacters;
use plana_gameplay::player_spawn::PlayerSpawns;
use plana_input::{InputActions, InputAxes};
use plana_world::system::SystemStage;

pub struct Template3d;

plana_dylib::game_library!(Template3d);

impl Game for Template3d {
    fn name(&self) -> &'static str {
        "template_3d"
    }

    fn register_types(&self, types: &mut GameTypes) {
        types.input_actions::<InputAction>();
        types.input_axes::<InputAxis>();
        types.states(PlayState::Playing);
        pause::register_types(types);
        pause_view_model::register_types(types);
    }

    fn add_systems(&self, systems: &mut GameSystems) {
        systems.on_player_joined(spawn_players);
        systems.add(SystemStage::Input, control_characters);
        pause::add_systems(systems);
        pause_view_model::add_systems(systems);
    }
}

/// Where the game is. Each state can have a screen, which the engine opens and closes with it (`types.screen`).
#[derive(Clone, Copy, Debug, Default, PartialEq, NamedEnum)]
pub enum PlayState {
    #[default]
    Playing,
}

/// What the player can do by a button; the keys are in input_bindings.
#[derive(Clone, Copy, Debug, PartialEq, InputActions)]
pub enum InputAction {
    Crouch,
    Jump,
    Menu,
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
