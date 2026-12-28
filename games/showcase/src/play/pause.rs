//! The menu key: a level that `has_pause_menu` stops under its menu and goes on from there, and every other one ends.

use plana_core::NamedEnum;
use plana_core::asset_path::UiScreenPath;
use plana_core::string_id::StringId;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::game_state::{GamePauseRequest, GameQuitRequest};
use plana_gameplay::player::{PlayerInputs, Players};
use plana_gameplay::ui::UiActionMessage;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::world::params::{Messages, Res, Sender};

use crate::play::PlayState;
use crate::play::goals::PlayLevel;

const RESUME: &str = "play.resume";
const QUIT: &str = "play.quit";

#[derive(Clone, Copy, Debug, Default, PartialEq, NamedEnum)]
pub enum PlayPause {
    #[default]
    PauseMenu,
}

fn use_menu_key(
    players: Players,
    inputs: Res<PlayerInputs>,
    levels: Query<&PlayLevel>,
    mut pauses: Sender<GamePauseRequest>,
    mut quits: Sender<GameQuitRequest>,
) {
    let menu = StringId::new("menu");
    if !players
        .iter()
        .any(|(_, player)| inputs.for_player(player).was_action_pressed(menu))
    {
        return;
    }
    if levels.first().is_some_and(|level| level.has_pause_menu) {
        pauses.send(GamePauseRequest::to(PlayPause::PauseMenu));
    } else {
        quits.send(GameQuitRequest {});
    }
}

fn use_pause_menu(
    actions: Messages<UiActionMessage>,
    mut pauses: Sender<GamePauseRequest>,
    mut quits: Sender<GameQuitRequest>,
) {
    for message in actions.iter() {
        match message.action.text() {
            RESUME => pauses.send(GamePauseRequest::resume()),
            QUIT => quits.send(GameQuitRequest {}),
            _ => {}
        }
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.pauses::<PlayPause>();
    types.screen(
        PlayPause::PauseMenu,
        UiScreenPath::from_text("game://ui/play/pause_menu.ui.json"),
    );
    types.ui_action(RESUME);
    types.ui_action(QUIT);
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .during_state(PlayState::Playing)
        .add(SystemStage::Input, use_menu_key);
    // While the game is paused, only the systems of the pause run.
    systems
        .during_state(PlayPause::PauseMenu)
        .add(SystemStage::Gameplay, use_pause_menu);
}
