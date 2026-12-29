//! Who plays, and which entity stands for each of them.

use log::error;
use plana_core::person_id::PersonId;
use plana_core::uuid::Uuid;
use plana_gameplay::player::{MAX_PLAYER_SLOTS, Player, Players, begin_player_join};
use plana_gameplay::save_game::SavedPlayer;
use plana_world::components::{Name, RUNTIME_WRITE, Replicated};
use plana_world::entity::{EntityId, EntityRef};
use plana_world::world::World;

/// The persons at this machine by input slot: its owner, then their guests.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct LocalPersons([PersonId; MAX_PLAYER_SLOTS]);

impl LocalPersons {
    pub fn of_owner(owner: PersonId) -> Self {
        Self(std::array::from_fn(|slot| match slot {
            0 => owner,
            _ => PersonId(Uuid::from_name(&format!(
                "plana://person/{owner}/guest/{slot}"
            ))),
        }))
    }
    pub fn owner(&self) -> PersonId {
        self.0[0]
    }
    /// Those who play while `count` do.
    pub fn first(&self, count: u32) -> &[PersonId] {
        &self.0[..count as usize]
    }
    pub fn slot_of(&self, person: PersonId) -> Option<u32> {
        let slot = self.0.iter().position(|&here| here == person)?;
        Some(slot as u32)
    }
    pub fn at(&self, slot: u32) -> PersonId {
        self.0[slot as usize]
    }
}

fn player_name(person: PersonId, slot: Option<u32>) -> String {
    match slot {
        Some(slot) => format!("PlayerSlot{slot}"),
        None => format!("RemotePlayer-{}", &person.to_string()[..8]),
    }
}

pub(crate) fn find_player(world: &World, person: PersonId) -> Option<EntityId> {
    let players = Players::of(world);
    let found = players.iter().find(|(_, player)| player.person == person);
    found.map(|(entity, _)| entity)
}

fn find_or_spawn_player(world: &mut World, person: PersonId, slot: Option<u32>) -> EntityId {
    if let Some(player) = find_player(world, person) {
        return player;
    }
    let uuid = Uuid::from_name(&format!("plana://player/{person}"));
    // A scene file or an edit can bring any UUID, and nobody can play without theirs.
    if let Some(other) = world.entities().find_by_uuid(uuid) {
        let name = world.get::<Name>(other).map(|name| name.name.clone());
        error!(
            "Removed entity '{}': it holds the uuid {uuid} of the player {person}",
            name.unwrap_or_default()
        );
        world.despawn(other);
    }
    let player = world
        .spawn_at_runtime(&RUNTIME_WRITE, &player_name(person, slot), uuid)
        .expect("the UUID of a player is free");
    world.insert(
        player,
        Player {
            person,
            connected: false,
            ..Player::default()
        },
    );
    world.insert(player, Replicated::default());
    player
}

/// `slot` is `None` for a person at another machine. A person who comes back goes on with what they steered before.
pub fn join_player(world: &mut World, person: PersonId, slot: Option<u32>) -> EntityId {
    let entity = find_or_spawn_player(world, person, slot);
    let player = world
        .get_mut::<Player>(entity)
        .expect("a player entity has a Player");
    if player.connected {
        return entity;
    }
    player.connected = true;
    player.slot = slot;
    let controlled = player.controlled;
    if let Some(name) = world.get_mut::<Name>(entity) {
        name.name = player_name(person, slot);
    }
    if world.entities().resolve(&controlled).is_none() && world.entities().is_host() {
        begin_player_join(world, entity);
    }
    entity
}

pub fn disconnect_player(world: &mut World, person: PersonId) {
    let player = find_player(world, person);
    if let Some(player) = player.and_then(|player| world.get_mut::<Player>(player)) {
        player.connected = false;
        player.slot = None;
    }
}

pub fn remove_local_player(world: &mut World, slot: u32) {
    let players = Players::of(world);
    let found = players.iter().find(|(_, player)| player.slot == Some(slot));
    if let Some((player, _)) = found {
        world.despawn(player);
    }
}

/// The save's players steer again what they steered. A person at this machine takes the place of the saved one in
/// their slot, unless they have a place of their own in the save. `local` are those by slot.
pub fn restore_players(world: &mut World, saved: &[SavedPlayer], local: &[PersonId]) {
    let is_saved = |person| saved.iter().any(|player| player.person == Some(person));
    for player in saved {
        let here = player
            .slot
            .and_then(|slot| local.get(slot as usize).copied());
        let person = match (player.person, here) {
            (None, here) => here,
            (Some(_), Some(here)) if !is_saved(here) => Some(here),
            (person, _) => person,
        };
        // Reading a save refuses one that has neither.
        let Some(person) = person else { continue };
        let entity = find_or_spawn_player(world, person, player.slot);
        if let Some(restored) = world.get_mut::<Player>(entity) {
            restored.controlled = Some(EntityRef::to(player.controlled));
        }
    }
}
