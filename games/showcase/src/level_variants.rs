//! Buttons that switch between the scenes of one level, such as its day and its night.

use plana_core::asset_path::{ScenePath, UiScreenPath};
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::game_state::SceneLoadRequest;
use plana_gameplay::ui::{OpenScreenRequest, UiActionMessage};
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::world::params::{Messages, ResMut, Sender};
use plana_world::{Component, Reflect};

const OPEN_VARIANT: &str = "showcase.open_variant";

/// Showcase: one scene of a level, such as its night
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct LevelVariant {
    pub title_key: String,
    pub scene: ScenePath,
}

/// Showcase: buttons that switch between the scenes of one level
#[derive(Clone, Debug, Reflect, Component)]
pub struct LevelVariants {
    pub screen: UiScreenPath,
    pub variants: Vec<LevelVariant>,
}

/// What the screens bind.
pub mod shown {
    use plana_world::{Reflect, Resource};

    use super::LevelVariant;

    /// Showcase: the scenes of the open level
    #[derive(Clone, Debug, PartialEq, Reflect, Resource)]
    #[resource(on_scene_load = Reset)]
    pub struct LevelVariants {
        #[field(transient, read_only)]
        pub opened: bool,
        #[field(transient, read_only)]
        pub variants: Vec<LevelVariant>,
    }
}

fn choose_variant(
    actions: Messages<UiActionMessage>,
    levels: Query<&LevelVariants>,
    mut shown: ResMut<shown::LevelVariants>,
    mut screens: Sender<OpenScreenRequest>,
    mut scenes: Sender<SceneLoadRequest>,
) {
    let Some(level) = levels.first() else {
        return;
    };
    if !shown.opened {
        shown.opened = true;
        shown.variants.clone_from(&level.variants);
        screens.send(OpenScreenRequest {
            path: level.screen.clone(),
        });
    }
    for message in actions.iter() {
        if message.action.text() == OPEN_VARIANT
            && let Some(row) = message.row
            && let Some(variant) = level.variants.get(row.item as usize)
        {
            scenes.send(SceneLoadRequest {
                path: Some(variant.scene.clone()),
                ..SceneLoadRequest::default()
            });
        }
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<LevelVariants>();
    types.resource::<shown::LevelVariants>();
    types.ui_action(OPEN_VARIANT);
}

pub fn add_systems(systems: &mut GameSystems) {
    systems.add(SystemStage::Gameplay, choose_variant);
}
