//! The state in which the game is paused, the key that pauses it, and the screen that opens then.

use plana_core::NamedEnum;
use plana_core::asset_path::UiScreenPath;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::game_state::GamePauseRequest;
use plana_gameplay::player::{PlayerInputs, Players};
use plana_world::system::SystemStage;
use plana_world::world::params::{Res, Sender};

use crate::{InputAction, PlayState};

#[derive(Clone, Copy, Debug, Default, PartialEq, NamedEnum)]
pub enum PlayPause {
    #[default]
    PauseMenu,
}

fn open_pause_menu(
    players: Players,
    inputs: Res<PlayerInputs>,
    mut pauses: Sender<GamePauseRequest>,
) {
    let is_asked = players.iter().any(|(_, player)| {
        inputs
            .for_player(player)
            .was_action_pressed(InputAction::Menu)
    });
    if is_asked {
        pauses.send(GamePauseRequest::to(PlayPause::PauseMenu));
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.pauses::<PlayPause>();
    types.screen(
        PlayPause::PauseMenu,
        UiScreenPath::new("game://ui/pause_menu.ui.json"),
    );
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .during_state(PlayState::Playing)
        .add(SystemStage::Input, open_pause_menu);
}
