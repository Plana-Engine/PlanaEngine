use plana_core::asset_path::UiScreenPath;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::interaction::InteractionMessage;
use plana_gameplay::ui::{CloseScreenRequest, OpenScreenRequest, UiActionMessage};
use plana_world::components::{SequencePlayRequest, SequencePlayerRuntime};
use plana_world::entity::EntityRef;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::world::Entities;
use plana_world::world::params::{Messages, Sender};
use plana_world::{Component, Reflect};

use crate::play::PlayState;
use crate::play::goals::ReachGoalRequest;

/// Sent by the screen of a video when the video ends or the player skips it.
const CLOSE_VIDEO: &str = "sequence_showcase.close_video";

/// Showcase: using it plays a sequence from its start
#[derive(Clone, Debug, Reflect, Component)]
pub struct SequenceButton {
    /// Entity with a SequencePlayer
    pub player: EntityRef,
    #[field(transient, read_only)]
    pub playing: bool,
}

/// Showcase: using it opens the screen that shows a video
#[derive(Clone, Debug, Reflect, Component)]
pub struct VideoButton {
    pub screen: UiScreenPath,
}

fn press_stage_buttons(
    entities: &Entities,
    interactions: Messages<InteractionMessage>,
    mut sequence_buttons: Query<&mut SequenceButton>,
    video_buttons: Query<&VideoButton>,
    mut sequences: Sender<SequencePlayRequest>,
    mut screens: Sender<OpenScreenRequest>,
) {
    for interaction in interactions.iter() {
        let Some(button) = entities.resolve(&interaction.target) else {
            continue;
        };
        if let Some(button) = sequence_buttons.get_mut(button) {
            button.playing = true;
            sequences.send(SequencePlayRequest {
                target: button.player,
                time_sec: Some(0.0),
                ..SequencePlayRequest::default()
            });
        }
        if let Some(button) = video_buttons.get(button) {
            screens.send(OpenScreenRequest {
                path: button.screen.clone(),
            });
        }
    }
}

fn notice_sequence_ends(
    entities: &Entities,
    mut buttons: Query<&mut SequenceButton>,
    players: Query<&SequencePlayerRuntime>,
    mut goals: Sender<ReachGoalRequest>,
) {
    for button in &mut buttons {
        let player = entities.resolve(&button.player);
        let has_ended = player
            .and_then(|player| players.get(player))
            .is_some_and(|player| player.started && player.at_end);
        if button.playing && has_ended {
            button.playing = false;
            goals.send(ReachGoalRequest::of("watch_cutscene"));
        }
    }
}

fn close_video(
    actions: Messages<UiActionMessage>,
    buttons: Query<&VideoButton>,
    mut screens: Sender<CloseScreenRequest>,
    mut goals: Sender<ReachGoalRequest>,
) {
    if actions
        .iter()
        .any(|message| message.action.text() == CLOSE_VIDEO)
    {
        for button in &buttons {
            screens.send(CloseScreenRequest {
                path: button.screen.clone(),
            });
        }
        goals.send(ReachGoalRequest::of("watch_video"));
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<SequenceButton>();
    types.component::<VideoButton>();
    types.ui_action(CLOSE_VIDEO);
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::Gameplay, press_stage_buttons)
        .only_in(PlayState::Playing);
    systems
        .add(SystemStage::Gameplay, notice_sequence_ends)
        .after(press_stage_buttons)
        .only_in(PlayState::Playing);
    systems
        .add(SystemStage::Gameplay, close_video)
        .only_in(PlayState::Playing);
}
