//! What a button or the `cancel_action` of a level's screen names to end the game.

use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::game_state::GameQuitRequest;
use plana_gameplay::ui::{Actions, UiActions};
use plana_world::system::SystemStage;
use plana_world::world::params::Sender;

/// What a level without a pause menu asks for.
#[derive(Clone, Debug, UiActions)]
pub enum GameAction {
    Quit,
}

fn quit(actions: Actions<GameAction>, mut quits: Sender<GameQuitRequest>) {
    for GameAction::Quit in actions.iter() {
        quits.send(GameQuitRequest {});
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.ui_actions::<GameAction>();
}

pub fn add_systems(systems: &mut GameSystems) {
    systems.add(SystemStage::Gameplay, quit);
}
