//! The same bells in front of and behind whoever stands between, with and without the sound for headphones.

use plana_core::asset_path::SoundCuePath;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::interaction::{InteractionMessage, Offers};
use plana_world::components::SoundPlayRequest;
use plana_world::entity::{EntityId, EntityRef};
use plana_world::player_settings::{HeadphoneSound, SoundSettingsRequest};
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::Entities;
use plana_world::world::params::{Messages, Res, Sender};
use plana_world::{Component, Reflect};

use crate::play::PlayState;

/// Showcase: each use sets the next kind of headphone sound, then rings bells here and behind the listener in turn
#[derive(Clone, Debug, Reflect, Component)]
pub struct HeadphoneSwitch {
    pub cue: Option<SoundCuePath>,
    /// Where the bells ring behind the listener
    pub behind: Option<EntityRef>,
    /// Time for the setting to take effect
    #[field(default = 0.3, at_least = 0.0)]
    pub first_ring_sec: f32,
    #[field(default = 1.6, at_least = 0.0)]
    pub ring_interval_sec: f32,
    /// Here and behind count as two
    #[field(default = 4)]
    pub rings: u32,
    /// What the last use set
    #[field(transient, read_only)]
    pub chosen: HeadphoneSound,
    #[field(transient, read_only)]
    pub rings_done: Option<u32>,
    #[field(transient, read_only)]
    pub next_ring_sec: f32,
}

fn after(sound: HeadphoneSound) -> HeadphoneSound {
    match sound {
        HeadphoneSound::Automatic => HeadphoneSound::On,
        HeadphoneSound::On => HeadphoneSound::Off,
        HeadphoneSound::Off => HeadphoneSound::Automatic,
    }
}

fn offer_next_sound(mut offers: Offers<HeadphoneSwitch>) {
    for mut offer in offers.iter_mut() {
        offer.set_prompt(match after(offer.thing.chosen) {
            HeadphoneSound::Automatic => "prompt.headphones_automatic",
            HeadphoneSound::On => "prompt.headphones_on",
            HeadphoneSound::Off => "prompt.headphones_off",
        });
    }
}

fn use_headphone_switches(
    entities: &Entities,
    interactions: Messages<InteractionMessage>,
    mut switches: Query<&mut HeadphoneSwitch>,
    mut settings: Sender<SoundSettingsRequest>,
) {
    for interaction in interactions.iter() {
        let switch = entities.resolve(&interaction.target);
        let Some(switch) = switch.and_then(|entity| switches.get_mut(entity)) else {
            continue;
        };
        switch.chosen = after(switch.chosen);
        switch.rings_done = Some(0);
        switch.next_ring_sec = switch.first_ring_sec;
        settings.send(SoundSettingsRequest {
            headphones: Some(switch.chosen),
            ..SoundSettingsRequest::default()
        });
    }
}

fn ring_bells(
    entities: &Entities,
    time: Res<FixedTime>,
    mut switches: Query<(EntityId, &mut HeadphoneSwitch)>,
    mut sounds: Sender<SoundPlayRequest>,
) {
    for (entity, switch) in &mut switches {
        let Some(done) = switch.rings_done else {
            continue;
        };
        switch.next_ring_sec -= time.delta_sec;
        if switch.next_ring_sec > 0.0 {
            continue;
        }
        let emitter = if done % 2 == 0 {
            Some(entities.make_ref(entity))
        } else {
            switch.behind
        };
        if let (Some(cue), Some(emitter)) = (&switch.cue, emitter) {
            sounds.send(SoundPlayRequest {
                cue: cue.clone(),
                emitter: Some(emitter),
                ..SoundPlayRequest::default()
            });
        }
        switch.next_ring_sec += switch.ring_interval_sec;
        switch.rings_done = (done + 1 < switch.rings).then_some(done + 1);
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<HeadphoneSwitch>();
}

pub fn add_systems(systems: &mut GameSystems) {
    systems.add_interaction_rule(offer_next_sound);
    systems
        .add(SystemStage::Gameplay, use_headphone_switches)
        .only_in(PlayState::Playing);
    systems
        .add(SystemStage::Gameplay, ring_bells)
        .only_in(PlayState::Playing);
}
