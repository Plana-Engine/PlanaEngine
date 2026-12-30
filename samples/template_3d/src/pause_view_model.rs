//! The ViewModel of the pause menu: what its buttons do and the values that it shows. The View is
//! content/ui/pause_menu.ui.json, and the Model is the engine's `SoundSettings`; a game's own data gets a file of its own.
//! Every other screen of the game is made the same way.

use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::game_state::{GamePauseRequest, GameQuitRequest};
use plana_gameplay::ui::{Actions, UiActions};
use plana_gameplay::view_text;
use plana_world::player_settings::{SoundSettings, SoundSettingsRequest};
use plana_world::system::SystemStage;
use plana_world::world::params::{Res, Sender};
use plana_world::{Reflect, ViewModel};

use crate::pause::PlayPause;

/// What the player does in the pause menu; the screen names `Resume` as `pause.resume`.
#[derive(Clone, Debug, UiActions)]
pub enum PauseAction {
    Resume,
    /// 0 to 100
    SetVolume(f32),
    Quit,
}

fn use_pause_menu(
    actions: Actions<PauseAction>,
    mut pauses: Sender<GamePauseRequest>,
    mut sounds: Sender<SoundSettingsRequest>,
    mut quits: Sender<GameQuitRequest>,
) {
    for action in actions.iter() {
        match action {
            PauseAction::Resume => pauses.send(GamePauseRequest::resume()),
            PauseAction::SetVolume(percent) => sounds.send(SoundSettingsRequest {
                master_volume: Some(percent / 100.0),
                ..SoundSettingsRequest::default()
            }),
            PauseAction::Quit => quits.send(GameQuitRequest {}),
        }
    }
}

/// What the player hears, as a menu shows it
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct SoundViewModel {
    /// Of the slider, 0 to 100
    pub volume: f32,
    pub volume_text: String,
}

/// Only reads. The words around the number are in content/localization.
fn sound_view_model(settings: Res<SoundSettings>) -> SoundViewModel {
    SoundViewModel {
        volume: 100.0 * settings.master_volume,
        volume_text: view_text::percent_number(settings.master_volume),
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.view_model(sound_view_model);
    types.ui_actions::<PauseAction>();
}

pub fn add_systems(systems: &mut GameSystems) {
    // While the game is paused, only the systems of the pause run.
    systems
        .during_state(PlayPause::PauseMenu)
        .add(SystemStage::Gameplay, use_pause_menu);
}
