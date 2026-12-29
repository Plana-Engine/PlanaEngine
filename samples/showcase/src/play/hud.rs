//! What the player sees on screen. Each game state has one screen, which the engine opens and closes with the state;
//! the bindings of the HUD (content/ui/play/hud.ui.json) show ViewModels of the things of the game,
//! such as `KeyRingViewModel`. Every text is a key of the string table.

use plana_core::asset_path::UiScreenPath;
use plana_gameplay::game::GameTypes;
use plana_gameplay::player::Players;
use plana_world::entity::EntityId;

use crate::play::PlayState;

pub fn find_character(players: &Players) -> Option<EntityId> {
    let mut all = players.iter();
    all.find_map(|(_, player)| players.controlled_by(player))
}

pub fn register_types(types: &mut GameTypes) {
    for (state, screen) in [(PlayState::Playing, "hud"), (PlayState::Caught, "caught")] {
        let screen = UiScreenPath::from_text(format!("game://ui/play/{screen}.ui.json"));
        types.screen(state, screen);
    }
}
