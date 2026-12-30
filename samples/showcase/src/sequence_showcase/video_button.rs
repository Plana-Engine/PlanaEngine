//! A button that shows a video on a screen, and the screen that closes when it ends.

use plana_core::asset_path::UiScreenPath;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::interaction::InteractionMessage;
use plana_gameplay::ui::{Actions, CloseScreenRequest, OpenScreenRequest, UiActions};
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::world::Entities;
use plana_world::world::params::{Messages, Sender};
use plana_world::{Component, Reflect};

use crate::play::PlayState;
use crate::play::goals::ReachGoalRequest;

/// What the screen of a video asks for.
#[derive(Clone, Debug, UiActions)]
pub enum VideoAction {
    /// The video ended or the player skips it.
    Close,
}

/// Showcase: using it opens the screen that shows a video
#[derive(Clone, Debug, Reflect, Component)]
pub struct VideoButton {
    pub screen: UiScreenPath,
}

fn press_video_buttons(
    entities: &Entities,
    interactions: Messages<InteractionMessage>,
    buttons: Query<&VideoButton>,
    mut screens: Sender<OpenScreenRequest>,
) {
    for interaction in interactions.iter() {
        let button = entities.resolve(&interaction.target);
        if let Some(button) = button.and_then(|button| buttons.get(button)) {
            screens.send(OpenScreenRequest {
                path: button.screen.clone(),
            });
        }
    }
}

fn close_video(
    actions: Actions<VideoAction>,
    buttons: Query<&VideoButton>,
    mut screens: Sender<CloseScreenRequest>,
    mut goals: Sender<ReachGoalRequest>,
) {
    if actions.iter().next().is_some() {
        for button in &buttons {
            screens.send(CloseScreenRequest {
                path: button.screen.clone(),
            });
        }
        goals.send(ReachGoalRequest::of("watch_video"));
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<VideoButton>();
    types.ui_actions::<VideoAction>();
}

pub fn add_systems(systems: &mut GameSystems) {
    let mut playing = systems.during_state(PlayState::Playing);
    playing.add(SystemStage::Gameplay, press_video_buttons);
    playing.add(SystemStage::Gameplay, close_video);
}
