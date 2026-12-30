//! The keys of the level: one stands everything up again, one ends the level.

use plana_core::asset_path::{ScenePath, UiScreenPath};
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::game_state::{GameQuitRequest, SceneLoadRequest};
use plana_gameplay::player::{PlayerInputs, Players};
use plana_gameplay::ui::OpenScreenRequest;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::world::params::{Res, Sender};
use plana_world::{Component, Reflect};

use crate::input_action::InputAction;

/// Destruction showcase: opens the screen that names the keys, and loads the scene again to stand everything up
#[derive(Clone, Debug, Reflect, Component)]
pub struct LevelKeys {
    pub screen: UiScreenPath,
    pub scene: ScenePath,
    #[field(transient, read_only)]
    pub opened: bool,
}

fn use_level_keys(
    players: Players,
    inputs: Res<PlayerInputs>,
    mut levels: Query<&mut LevelKeys>,
    mut screens: Sender<OpenScreenRequest>,
    mut scenes: Sender<SceneLoadRequest>,
    mut quits: Sender<GameQuitRequest>,
) {
    let Some(level) = levels.first_mut() else {
        return;
    };
    if !level.opened {
        level.opened = true;
        screens.send(OpenScreenRequest {
            path: level.screen.clone(),
        });
    }
    for (_, player) in players.iter() {
        let input = inputs.for_player(player);
        if input.was_action_pressed(InputAction::Menu) {
            quits.send(GameQuitRequest {});
        }
        if input.was_action_pressed(InputAction::StartOver) {
            scenes.send(SceneLoadRequest {
                path: Some(level.scene.clone()),
                ..SceneLoadRequest::default()
            });
        }
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<LevelKeys>();
}

pub fn add_systems(systems: &mut GameSystems) {
    systems.add(SystemStage::Gameplay, use_level_keys);
}
