//! The ViewModel of the views: what the buttons do and the values that are shown. The Model is `view_camera`.

use plana_core::ui_control::UiRowPlace;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::ui::{Actions, UiActions};
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::{Reflect, ViewModel};

use crate::choice_item::{ChoiceItem, choice_items};
use crate::view_camera::{ViewCamera, film_view};

/// What the player does with the camera.
#[derive(Clone, Debug, UiActions)]
pub enum CameraViewAction {
    Choose(UiRowPlace),
}

pub(crate) fn choose_view(actions: Actions<CameraViewAction>, mut cameras: Query<&mut ViewCamera>) {
    let Some(camera) = cameras.first_mut() else {
        return;
    };
    for CameraViewAction::Choose(row) in actions.iter() {
        if (row.item as usize) < camera.views.len() {
            camera.view = row.item;
        }
    }
}

/// Showcase: the views to film the level from
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct ViewCameraViewModel {
    pub views: Vec<ChoiceItem>,
}

fn view_camera_view_model(cameras: Query<&ViewCamera>) -> ViewCameraViewModel {
    let Some(camera) = cameras.first() else {
        return ViewCameraViewModel::default();
    };
    let views = camera.views.iter();
    let names = views.map(|view| format!("camera_view.{}", view.name));
    ViewCameraViewModel {
        views: choice_items(names, camera.view),
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.ui_actions::<CameraViewAction>();
    types.view_model(view_camera_view_model);
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::Gameplay, choose_view)
        .before(film_view);
}
