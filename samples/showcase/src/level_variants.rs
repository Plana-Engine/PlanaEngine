//! Buttons that switch between the scenes of one level, such as its day and its night.

use plana_core::asset_path::{ScenePath, UiScreenPath};
use plana_core::ui_control::UiRowPlace;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::game_state::SceneLoadRequest;
use plana_gameplay::ui::{Actions, OpenScreenRequest, UiActions};
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::world::params::Sender;
use plana_world::{Component, Reflect, ViewModel};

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
    #[field(transient)]
    pub opened: bool,
}

/// What the player does with them.
#[derive(Clone, Debug, UiActions)]
pub enum LevelVariantAction {
    Open(UiRowPlace),
}

fn open_variants(
    actions: Actions<LevelVariantAction>,
    mut levels: Query<&mut LevelVariants>,
    mut screens: Sender<OpenScreenRequest>,
    mut scenes: Sender<SceneLoadRequest>,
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
    for LevelVariantAction::Open(row) in actions.iter() {
        if let Some(variant) = level.variants.get(row.item as usize) {
            scenes.send(SceneLoadRequest {
                path: Some(variant.scene.clone()),
                ..SceneLoadRequest::default()
            });
        }
    }
}

/// Showcase: the scenes of the open level
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct LevelVariantsViewModel {
    pub variants: Vec<LevelVariant>,
}

fn view_level_variants(levels: Query<&LevelVariants>) -> LevelVariantsViewModel {
    let level = levels.first();
    LevelVariantsViewModel {
        variants: level.map_or_else(Vec::new, |level| level.variants.clone()),
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<LevelVariants>();
    types.ui_actions::<LevelVariantAction>();
    types.view_model(view_level_variants);
}

pub fn add_systems(systems: &mut GameSystems) {
    systems.add(SystemStage::Gameplay, open_variants);
}
