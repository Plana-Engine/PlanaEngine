//! What a button or the `cancel_action` of a level's screen names to end the game.

use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::game_state::GameQuitRequest;
use plana_gameplay::ui::UiActionMessage;
use plana_world::system::SystemStage;
use plana_world::world::params::{Messages, Sender};

const QUIT: &str = "showcase.quit";

fn quit(actions: Messages<UiActionMessage>, mut quits: Sender<GameQuitRequest>) {
    if actions.iter().any(|message| message.action.text() == QUIT) {
        quits.send(GameQuitRequest {});
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.ui_action(QUIT);
}

pub fn add_systems(systems: &mut GameSystems) {
    systems.add(SystemStage::Gameplay, quit);
}
