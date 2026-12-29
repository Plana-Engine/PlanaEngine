//! The ViewModel of the scenes of a level: what the buttons do and the values that are shown. The Model is
//! `level_variants`.

use plana_core::ui_control::UiRowPlace;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::game_state::SceneLoadRequest;
use plana_gameplay::ui::{Actions, UiActions};
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::world::params::Sender;
use plana_world::{Reflect, ViewModel};

use crate::level_variants::{LevelVariant, LevelVariants};

/// What the player does with them.
#[derive(Clone, Debug, UiActions)]
pub enum LevelVariantAction {
    Open(UiRowPlace),
}

fn open_variant(
    actions: Actions<LevelVariantAction>,
    levels: Query<&LevelVariants>,
    mut scenes: Sender<SceneLoadRequest>,
) {
    let Some(level) = levels.first() else {
        return;
    };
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

fn level_variants_view_model(levels: Query<&LevelVariants>) -> LevelVariantsViewModel {
    let level = levels.first();
    LevelVariantsViewModel {
        variants: level.map_or_else(Vec::new, |level| level.variants.clone()),
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.ui_actions::<LevelVariantAction>();
    types.view_model(level_variants_view_model);
}

pub fn add_systems(systems: &mut GameSystems) {
    systems.add(SystemStage::Gameplay, open_variant);
}
