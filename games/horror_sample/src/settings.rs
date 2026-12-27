//! The graphics settings screen (game://ui/settings.ui.json), opened from the title with the "menu" action. The engine
//! keeps the quality that its dropdown picks in the player settings file.

use plana_core::asset_path::UiScreenPath;
use plana_core::ui_control::UiControlValue;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::player::{PlayerInputs, Players};
use plana_gameplay::ui::{CloseScreenRequest, OpenScreenRequest, UiActionMessage};
use plana_world::player_settings::{GraphicsQuality, GraphicsSettings, GraphicsSettingsRequest};
use plana_world::system::SystemStage;
use plana_world::world::params::{Messages, Res, ResMut, Sender};
use plana_world::{Reflect, Resource};

use crate::flow::{HorrorState, is_pressed};

/// Horror sample settings screen: the values its bindings show (game://ui/settings.ui.json)
#[derive(Clone, Debug, PartialEq, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
pub struct HorrorSettings {
    /// Dropdown row of the player's graphics quality: 0 High, 1 Medium, 2 Low
    #[field(transient, read_only)]
    pub graphics_quality: u32,
}

const QUALITY_OF_ROW: [GraphicsQuality; 3] = [
    GraphicsQuality::High,
    GraphicsQuality::Medium,
    GraphicsQuality::Low,
];
const CHOOSE_QUALITY: &str = "horror.graphics_quality";
const CLOSE_SETTINGS: &str = "horror.close_settings";

fn screen() -> UiScreenPath {
    UiScreenPath::from_text("game://ui/settings.ui.json")
}

fn open_settings(
    players: Players,
    inputs: Res<PlayerInputs>,
    mut screens: Sender<OpenScreenRequest>,
) {
    if is_pressed(&players, &inputs, "menu") {
        screens.send(OpenScreenRequest { path: screen() });
    }
}

fn handle_settings_actions(
    actions: Messages<UiActionMessage>,
    mut settings: Sender<GraphicsSettingsRequest>,
    mut screens: Sender<CloseScreenRequest>,
) {
    for message in actions.iter() {
        match message.action.text() {
            CHOOSE_QUALITY => {
                if let UiControlValue::Option(row) = message.value
                    && let Some(&quality) = QUALITY_OF_ROW.get(row as usize)
                {
                    settings.send(GraphicsSettingsRequest { quality });
                }
            }
            CLOSE_SETTINGS => screens.send(CloseScreenRequest { path: screen() }),
            _ => {}
        }
    }
}

fn show_settings(settings: Res<GraphicsSettings>, mut shown: ResMut<HorrorSettings>) {
    let row = QUALITY_OF_ROW
        .iter()
        .position(|&quality| quality == settings.quality);
    if let Some(row) = row {
        shown.graphics_quality = row as u32;
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.resource::<HorrorSettings>();
    types.ui_action(CHOOSE_QUALITY);
    types.ui_action(CLOSE_SETTINGS);
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::Input, open_settings)
        .only_in(HorrorState::Title);
    systems
        .add(SystemStage::Gameplay, handle_settings_actions)
        .only_in(HorrorState::Title);
    systems
        .add(SystemStage::Gameplay, show_settings)
        .only_in(HorrorState::Title);
}
