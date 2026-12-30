//! The Model of the scenes of one level, such as its day and its night, between which the player switches.

use plana_core::asset_path::{ScenePath, UiScreenPath};
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::ui::OpenScreenRequest;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::world::params::Sender;
use plana_world::{Component, Reflect};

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

fn open_variants(mut levels: Query<&mut LevelVariants>, mut screens: Sender<OpenScreenRequest>) {
    let Some(level) = levels.first_mut() else {
        return;
    };
    if !level.opened {
        level.opened = true;
        screens.send(OpenScreenRequest {
            path: level.screen.clone(),
        });
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<LevelVariants>();
}

pub fn add_systems(systems: &mut GameSystems) {
    systems.add(SystemStage::Gameplay, open_variants);
}
