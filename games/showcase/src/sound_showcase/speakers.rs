use plana_core::asset_path::SoundCuePath;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::interaction::InteractionMessage;
use plana_world::components::SoundPlayRequest;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::world::Entities;
use plana_world::world::params::{Messages, Sender};
use plana_world::{Component, Reflect};

use crate::play::PlayState;

/// Showcase: using it plays the cue where it stands
#[derive(Clone, Debug, Reflect, Component)]
pub struct Speaker {
    pub cue: Option<SoundCuePath>,
}

fn play_speakers(
    entities: &Entities,
    interactions: Messages<InteractionMessage>,
    speakers: Query<&Speaker>,
    mut sounds: Sender<SoundPlayRequest>,
) {
    for interaction in interactions.iter() {
        let speaker = entities.resolve(&interaction.target);
        let speaker = speaker.and_then(|entity| speakers.get(entity));
        if let Some(cue) = speaker.and_then(|speaker| speaker.cue.as_ref()) {
            sounds.send(SoundPlayRequest {
                cue: cue.clone(),
                emitter: Some(interaction.target),
                ..SoundPlayRequest::default()
            });
        }
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<Speaker>();
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .during_state(PlayState::Playing)
        .add(SystemStage::Gameplay, play_speakers);
}
