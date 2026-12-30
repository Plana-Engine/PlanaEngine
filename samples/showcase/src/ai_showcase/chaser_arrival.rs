//! How a chaser comes into a level: the first time the player picks up a key it appears at the `ChaserStart`, which may
//! play a cutscene that the chaser waits for.

use plana_ai::behavior::AiController;
use plana_core::asset_path::PrefabPath;
use plana_core::string_id::StringId;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_world::components::{SequencePlayRequest, SequencePlayer, Transform};
use plana_world::entity::EntityId;
use plana_world::prefab::SpawnOptions;
use plana_world::query::{Query, With};
use plana_world::system::SystemStage;
use plana_world::world::params::{Messages, Res, Sender};
use plana_world::world::{Commands, Entities};
use plana_world::{Component, Reflect};

use crate::ai_showcase::chaser::Chaser;
use crate::play::PlayState;
use crate::play::checkpoints::Checkpoint;
use crate::play::messages::KeyPickedUpMessage;

/// Showcase: marker where the chaser appears with the first key
#[derive(Clone, Debug, Reflect, Component)]
pub struct ChaserStart {}

/// A loaded checkpoint brings the chaser back to its marker: where it stood may be too close to a player who starts
/// over.
#[allow(clippy::too_many_arguments)]
fn spawn_chaser(
    entities: &Entities,
    keys: Messages<KeyPickedUpMessage>,
    checkpoint: Res<Checkpoint>,
    chasers: Query<EntityId, With<Chaser>>,
    mut starts: Query<(EntityId, &Transform, Option<&mut SequencePlayer>), With<ChaserStart>>,
    commands: Commands,
    mut cutscenes: Sender<SequencePlayRequest>,
) {
    let is_first_key = !keys.is_empty();
    if !(is_first_key || checkpoint.reached) || chasers.first().is_some() {
        return;
    }
    let Some((start, place, reveal)) = (&mut starts).into_iter().next() else {
        return;
    };
    let body = commands.spawn_prefab(
        &PrefabPath::new("game://prefabs/ai_showcase/chaser.prefab.json"),
        SpawnOptions::at(place.position)
            .with_rotation(place.rotation)
            .with_name("Chaser"),
    );
    let reveal = reveal.filter(|_| is_first_key);
    let waits_for_reveal = reveal.is_some();
    if let Some(reveal) = reveal {
        // The track "Chaser" of the cutscene moves the body spawned just now.
        reveal.bindings.insert(StringId::new("Chaser"), body);
        let cutscene = entities.make_ref(start);
        cutscenes.send(SequencePlayRequest::play_from_start(cutscene));
    }
    commands.spawn_prefab(
        &PrefabPath::new("game://prefabs/ai_showcase/chaser_controller.prefab.json"),
        SpawnOptions::default()
            .edit_root::<AiController>(move |controller| controller.controlled = Some(body))
            .edit_root::<Chaser>(move |chaser| chaser.waits_for_reveal = waits_for_reveal),
    );
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<ChaserStart>();
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .during_state(PlayState::Playing)
        .add(SystemStage::Gameplay, spawn_chaser);
}
