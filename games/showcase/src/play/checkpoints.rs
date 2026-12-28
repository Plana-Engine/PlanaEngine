//! In a `PlayLevel` that `saves_on_key`, picking up a key saves the game, and a catch takes the round back there. The save holds the entities that the
//! prefabs mark `Saved` (the player character with its keys, memos and place, its camera, the key items) and
//! `Checkpoint`: doors and parts are not saved as entities, because a kinematic mover rests where the scene puts it,
//! so they load closed and open again on the first tick of play. The chaser starts over at its marker.

use plana_core::string_id::StringId;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::interaction::Interactable;
use plana_gameplay::kinematic_mover::MoverMoveRequest;
use plana_gameplay::save_game::SaveGameRequest;
use plana_world::components::Transform;
use plana_world::entity::{EntityId, EntityRef};
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::world::Entities;
use plana_world::world::params::{Messages, ResMut, Sender};
use plana_world::{Reflect, Resource};

use crate::interaction_showcase::doors::{Door, offer_open_or_close};
use crate::interaction_showcase::sliding_parts::SlidingPart;
use crate::play::PlayState;
use crate::play::goals::PlayLevel;
use crate::play::messages::{ExitReachedMessage, KeyPickedUpMessage, PlayerCaughtMessage};

pub fn checkpoint_slot() -> StringId {
    StringId::new("checkpoint")
}

/// Showcase: whether a checkpoint was saved, and the doors and parts to put back after loading it
#[derive(Clone, Debug, PartialEq, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
pub struct Checkpoint {
    pub reached: bool,
    pub unlocked_doors: Vec<EntityRef>,
    pub open_doors: Vec<EntityRef>,
    pub open_parts: Vec<EntityRef>,
    pub parts_opened_before: Vec<EntityRef>,
    /// False on the first tick of a loaded scene, until the doors and parts above are put back
    #[field(transient, read_only)]
    pub restored_since_load: bool,
}

fn restore_checkpoint(
    entities: &Entities,
    mut checkpoint: ResMut<Checkpoint>,
    mut doors: Query<(EntityId, &mut Door)>,
    mut parts: Query<(EntityId, &mut SlidingPart, &Transform)>,
    mut interactables: Query<&mut Interactable>,
    mut moves: Sender<MoverMoveRequest>,
) {
    if std::mem::replace(&mut checkpoint.restored_since_load, true) {
        return;
    }
    let mut offer = |entity, is_open| {
        if let Some(interactable) = interactables.get_mut(entity) {
            offer_open_or_close(interactable, is_open);
        }
    };
    for (entity, door) in &mut doors {
        let saved = entities.make_ref(entity);
        door.unlocked = checkpoint.unlocked_doors.contains(&saved);
        door.open = checkpoint.open_doors.contains(&saved);
        offer(entity, door.open);
        if door.open {
            moves.send(door.make_move(saved));
        }
    }
    for (entity, part, rest) in &mut parts {
        let saved = entities.make_ref(entity);
        part.opened_before = checkpoint.parts_opened_before.contains(&saved);
        part.open = checkpoint.open_parts.contains(&saved);
        offer(entity, part.open);
        if part.open {
            moves.send(part.make_move(saved, rest.rotation));
        }
    }
}

#[allow(clippy::too_many_arguments)]
fn save_checkpoint(
    entities: &Entities,
    levels: Query<&PlayLevel>,
    keys: Messages<KeyPickedUpMessage>,
    caught: Messages<PlayerCaughtMessage>,
    left: Messages<ExitReachedMessage>,
    doors: Query<(EntityId, &Door)>,
    parts: Query<(EntityId, &SlidingPart)>,
    mut checkpoint: ResMut<Checkpoint>,
    mut saves: Sender<SaveGameRequest>,
) {
    // A checkpoint is a moment of play, so a key taken as the round ends saves none.
    let saves_on_key = levels.first().is_some_and(|level| level.saves_on_key);
    if !saves_on_key || keys.is_empty() || !caught.is_empty() || !left.is_empty() {
        return;
    }
    let doors_that = |is: fn(&Door) -> bool| {
        let doors = doors.iter().filter(|(_, door)| is(door));
        doors.map(|(entity, _)| entities.make_ref(entity)).collect()
    };
    let parts_that = |is: fn(&SlidingPart) -> bool| {
        let parts = parts.iter().filter(|(_, part)| is(part));
        parts.map(|(entity, _)| entities.make_ref(entity)).collect()
    };
    *checkpoint = Checkpoint {
        reached: true,
        unlocked_doors: doors_that(|door| door.unlocked),
        open_doors: doors_that(|door| door.open),
        open_parts: parts_that(|part| part.open),
        parts_opened_before: parts_that(|part| part.opened_before),
        restored_since_load: true,
    };
    saves.send(SaveGameRequest {
        slot: checkpoint_slot(),
    });
}

pub fn register_types(types: &mut GameTypes) {
    types.resource::<Checkpoint>();
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::PostPhysics, restore_checkpoint)
        .only_in(PlayState::Playing);
    systems
        .add(SystemStage::Gameplay, save_checkpoint)
        .only_in(PlayState::Playing);
}
