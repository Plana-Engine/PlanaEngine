use std::cell::Cell;
use std::cmp::Reverse;
use std::collections::BinaryHeap;
use std::num::NonZeroU32;
use std::rc::Rc;

use crate::entity::{EntityId, EntityRef};
use crate::pool::{BLOCK, Revisions};
use crate::saved_blocks::SavedBlocks;
use plana_core::uuid::Uuid;
use rustc_hash::FxHashMap;

#[derive(Clone, Copy)]
struct Slot {
    generation: NonZeroU32,
    /// `None`: nobody lives here now.
    uuid: Option<Uuid>,
    /// Who lives here is out of the world and comes back to this place.
    is_parked: bool,
}

impl Slot {
    fn living(&self) -> Option<Uuid> {
        self.uuid.filter(|_| !self.is_parked)
    }
}

/// Which entities live, and which UUID each has.
pub struct Entities {
    slots: Vec<Slot>,
    /// One bit for each slot that somebody lives in, 64 to a block as in the component pools.
    living: Vec<u64>,
    free: BinaryHeap<Reverse<u32>>,
    /// The parked ones too, so that nobody else gets their UUIDs.
    by_uuid: FxHashMap<Uuid, EntityId>,
    parked_count: usize,
    revisions: Revisions,
    saved: SavedBlocks<Vec<Slot>>,
    /// A cell, because a system that queues a prefab spawn takes a UUID while others read the entities.
    pub(super) uuid_counter: Cell<u64>,
    pub(super) seed: u64,
    pub(super) local_peer: u32,
    /// Entities looked at so far by queries and searches: work that tests can count.
    pub(crate) visited: Cell<u64>,
}

/// The entities at the time of a snapshot.
pub(super) struct SavedEntities {
    blocks: Vec<Option<Rc<Vec<Slot>>>>,
    free: BinaryHeap<Reverse<u32>>,
    uuid_counter: u64,
}

/// The machine that hosts a multiplayer game. A game nobody else joined is hosted here too.
pub const HOST_PEER: u32 = 0;

impl Entities {
    pub(super) fn new(seed: u64) -> Self {
        Self {
            slots: Vec::new(),
            living: Vec::new(),
            free: BinaryHeap::new(),
            by_uuid: FxHashMap::default(),
            parked_count: 0,
            revisions: Revisions::default(),
            saved: SavedBlocks::default(),
            uuid_counter: Cell::new(0),
            seed,
            local_peer: HOST_PEER,
            visited: Cell::new(0),
        }
    }

    pub fn is_alive(&self, entity: EntityId) -> bool {
        self.uuid(entity).is_some()
    }
    pub fn uuid(&self, entity: EntityId) -> Option<Uuid> {
        let slot = self.slots.get(entity.index as usize)?;
        slot.living()
            .filter(|_| slot.generation == entity.generation)
    }
    /// For an entity that the caller knows to live.
    #[track_caller]
    pub fn expect_uuid(&self, entity: EntityId) -> Uuid {
        let uuid = self.uuid(entity);
        uuid.unwrap_or_else(|| panic!("{entity:?} is asked for its UUID after it is gone"))
    }
    pub fn find_by_uuid(&self, uuid: Uuid) -> Option<EntityId> {
        let entity = self.by_uuid.get(&uuid).copied();
        entity.filter(|&entity| self.is_alive(entity))
    }
    /// Whether the entity is out of the world for as long as nobody is near it.
    pub fn is_parked(&self, uuid: Uuid) -> bool {
        self.find_parked(uuid).is_some()
    }
    pub fn find_parked(&self, uuid: Uuid) -> Option<EntityId> {
        let entity = self.by_uuid.get(&uuid).copied();
        entity.filter(|&entity| !self.is_alive(entity))
    }
    pub fn parked_count(&self) -> usize {
        self.parked_count
    }
    /// Of all that exist, in the world or parked.
    pub fn count_with_parked(&self) -> usize {
        self.count() + self.parked_count
    }
    /// A link that resolves to nothing for an entity that is gone.
    pub fn make_ref(&self, entity: EntityId) -> EntityRef {
        self.find_ref(entity).unwrap_or_default()
    }
    /// The same for a link that may be `None`.
    pub fn find_ref(&self, entity: EntityId) -> Option<EntityRef> {
        let id = self.uuid(entity)?;
        Some(EntityRef {
            id,
            entity: Some(entity),
        })
    }
    /// Takes an `&EntityRef` and an `&Option<EntityRef>`.
    pub fn resolve<'a>(&self, reference: impl Into<Option<&'a EntityRef>>) -> Option<EntityId> {
        let reference = reference.into()?;
        let is_there = |&entity: &EntityId| self.uuid(entity) == Some(reference.id);
        let known = reference.entity.filter(is_there);
        known.or_else(|| self.find_by_uuid(reference.id))
    }
    pub fn count(&self) -> usize {
        self.by_uuid.len() - self.parked_count
    }
    pub fn slot_count(&self) -> usize {
        self.slots.len()
    }
    pub(super) fn free_count(&self) -> usize {
        self.free.len()
    }
    pub fn seed(&self) -> u64 {
        self.seed
    }
    pub fn local_peer(&self) -> u32 {
        self.local_peer
    }
    /// Whether this machine decides the rules of the game: always, except on a machine that joined another's game.
    pub fn is_host(&self) -> bool {
        self.local_peer == HOST_PEER
    }

    /// Every living entity, by index.
    pub fn all(&self) -> Vec<EntityId> {
        self.count_visits(self.slots.len());
        let living = |(index, slot): (u32, &Slot)| {
            slot.living().map(|_| EntityId {
                index,
                generation: slot.generation,
            })
        };
        (0..).zip(&self.slots).filter_map(living).collect()
    }

    /// Every entity in the world or out of it, by index.
    pub fn all_with_parked(&self) -> Vec<EntityId> {
        let slots = self.slots.iter().enumerate();
        let known = slots.filter(|(_, slot)| slot.uuid.is_some());
        known.map(|(index, _)| self.at(index)).collect()
    }
    /// In the world or out of it.
    pub fn uuid_with_parked(&self, entity: EntityId) -> Option<Uuid> {
        let slot = self.slots.get(entity.index as usize)?;
        slot.uuid.filter(|_| slot.generation == entity.generation)
    }

    pub(crate) fn count_visits(&self, count: usize) {
        self.visited.set(self.visited.get() + count as u64);
    }
    pub(crate) fn living_at(&self, index: u32) -> Option<EntityId> {
        let entity = self.at(index as usize);
        self.is_alive(entity).then_some(entity)
    }
    pub(crate) fn blocks(&self) -> usize {
        self.living.len()
    }
    pub(crate) fn living(&self, block: usize) -> u64 {
        self.living.get(block).copied().unwrap_or(0)
    }
    pub(crate) fn at(&self, index: usize) -> EntityId {
        EntityId {
            index: index as u32,
            generation: self.slots[index].generation,
        }
    }

    pub(crate) fn take_seeded_uuid(&self) -> Uuid {
        let seed = self.seed ^ u64::from(self.local_peer).wrapping_mul(0x9E37_79B9_7F4A_7C15);
        loop {
            // Wraps, because a damaged save can hold any counter.
            self.uuid_counter
                .set(self.uuid_counter.get().wrapping_add(1));
            let uuid = Uuid::from_seed(seed, self.uuid_counter.get());
            if !self.by_uuid.contains_key(&uuid) {
                return uuid;
            }
        }
    }

    /// `None` when the UUID is nil or in use.
    pub(super) fn spawn(&mut self, uuid: Uuid) -> Option<EntityId> {
        if uuid == Uuid::NIL || self.by_uuid.contains_key(&uuid) {
            return None;
        }
        let index = self.free.pop().map_or_else(
            || {
                self.slots.push(Slot {
                    generation: NonZeroU32::MIN,
                    uuid: None,
                    is_parked: false,
                });
                u32::try_from(self.slots.len() - 1).expect("fewer than 2^32 entities")
            },
            |Reverse(index)| index,
        );
        let slot = &mut self.slots[index as usize];
        slot.uuid = Some(uuid);
        let block = index as usize / BLOCK;
        if block >= self.living.len() {
            self.living.push(0);
            self.revisions.grow(block + 1);
        }
        self.revisions.note(block);
        self.living[block] |= 1 << (index as usize % BLOCK);
        let entity = EntityId {
            index,
            generation: slot.generation,
        };
        self.by_uuid.insert(uuid, entity);
        Some(entity)
    }

    fn release(slot: &mut Slot) {
        slot.uuid = None;
        slot.is_parked = false;
        slot.generation = slot.generation.checked_add(1).unwrap_or(NonZeroU32::MIN);
    }

    pub(super) fn despawn(&mut self, entity: EntityId) {
        let Some(uuid) = self.uuid(entity) else {
            return;
        };
        self.by_uuid.remove(&uuid);
        let index = entity.index as usize;
        Self::release(&mut self.slots[index]);
        self.living[index / BLOCK] &= !(1 << (index % BLOCK));
        self.free.push(Reverse(entity.index));
        self.revisions.note(index / BLOCK);
    }

    pub(super) fn set_parked(&mut self, entity: EntityId, is_parked: bool) {
        let index = entity.index as usize;
        let slot = &mut self.slots[index];
        if slot.uuid.is_none()
            || slot.generation != entity.generation
            || slot.is_parked == is_parked
        {
            return;
        }
        slot.is_parked = is_parked;
        self.living[index / BLOCK] ^= 1 << (index % BLOCK);
        self.revisions.note(index / BLOCK);
        if is_parked {
            self.parked_count += 1;
        } else {
            self.parked_count -= 1;
        }
    }

    /// Takes the saved entities; the seed, the machine and the visited count stay as they are now.
    pub(super) fn restore(&mut self, saved: &SavedEntities) {
        self.slots = saved
            .blocks
            .iter()
            .flatten()
            .flat_map(|block| block.iter().copied())
            .collect();
        self.free.clone_from(&saved.free);
        self.uuid_counter.set(saved.uuid_counter);
        self.living = vec![0; saved.blocks.len()];
        self.by_uuid.clear();
        self.parked_count = 0;
        for (index, slot) in self.slots.iter().enumerate() {
            let Some(uuid) = slot.uuid else {
                continue;
            };
            let entity = self.at(index);
            self.by_uuid.insert(uuid, entity);
            if slot.is_parked {
                self.parked_count += 1;
            } else {
                self.living[index / BLOCK] |= 1 << (index % BLOCK);
            }
        }
        self.revisions.grow(saved.blocks.len());
        self.revisions.note_everywhere();
    }

    pub(super) fn save(&self) -> SavedEntities {
        let copy = |block: usize| {
            let slots = self.slots.chunks(BLOCK).nth(block)?;
            Some(slots.to_vec())
        };
        let revision = |block: usize| self.revisions.of(block);
        SavedEntities {
            blocks: self.saved.save(self.living.len(), revision, copy),
            free: self.free.clone(),
            uuid_counter: self.uuid_counter.get(),
        }
    }

    pub(super) fn clear(&mut self) {
        self.slots
            .iter_mut()
            .filter(|slot| slot.uuid.is_some())
            .for_each(Self::release);
        self.living.fill(0);
        self.revisions.note_everywhere();
        self.free = (0..)
            .zip(&self.slots)
            .map(|(index, _)| Reverse(index))
            .collect();
        self.by_uuid.clear();
        self.parked_count = 0;
    }
}
