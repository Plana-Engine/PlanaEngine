//! A button that plays a cutscene.

use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::interaction::InteractionMessage;
use plana_world::components::{SequencePlayRequest, SequencePlayerRuntime};
use plana_world::entity::EntityRef;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::world::Entities;
use plana_world::world::params::{Messages, Sender};
use plana_world::{Component, Reflect};

use crate::play::PlayState;
use crate::play::goals::ReachGoalRequest;

/// Showcase: using it plays a sequence from its start
#[derive(Clone, Debug, Reflect, Component)]
pub struct SequenceButton {
    /// Entity with a SequencePlayer
    pub player: EntityRef,
    #[field(transient, read_only)]
    pub playing: bool,
}

fn press_sequence_buttons(
    entities: &Entities,
    interactions: Messages<InteractionMessage>,
    mut buttons: Query<&mut SequenceButton>,
    mut sequences: Sender<SequencePlayRequest>,
) {
    for interaction in interactions.iter() {
        let button = entities.resolve(&interaction.target);
        if let Some(button) = button.and_then(|button| buttons.get_mut(button)) {
            button.playing = true;
            sequences.send(SequencePlayRequest::play_from_start(button.player));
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

pub fn register_types(types: &mut GameTypes) {
    types.component::<SequenceButton>();
}

pub fn add_systems(systems: &mut GameSystems) {
    let mut playing = systems.during_state(PlayState::Playing);
    playing.add(SystemStage::Gameplay, press_sequence_buttons);
    playing
        .add(SystemStage::Gameplay, notice_sequence_ends)
        .after(press_sequence_buttons);
}
