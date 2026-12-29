use std::cell::Cell;
use std::cmp::Reverse;
use std::collections::BinaryHeap;
use std::num::NonZeroU32;

use crate::entity::{EntityId, EntityRef};
use crate::pool::BLOCK;
use plana_core::uuid::Uuid;
use rustc_hash::FxHashMap;

#[derive(Clone, Copy)]
struct Slot {
    generation: NonZeroU32,
    /// `None`: nobody lives here now.
    uuid: Option<Uuid>,
}

/// Which entities live, and which UUID each has.
#[derive(Clone)]
pub struct Entities {
    slots: Vec<Slot>,
    /// One bit for each slot that somebody lives in, 64 to a block as in the component pools.
    living: Vec<u64>,
    free: BinaryHeap<Reverse<u32>>,
    by_uuid: FxHashMap<Uuid, EntityId>,
    /// A cell, because a system that queues a prefab spawn takes a UUID while others read the entities.
    pub(super) uuid_counter: Cell<u64>,
    pub(super) seed: u64,
    pub(super) local_peer: u32,
    /// Entities looked at so far by queries and searches: work that tests can count.
    pub(crate) visited: Cell<u64>,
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
        slot.uuid.filter(|_| slot.generation == entity.generation)
    }
    /// For an entity that the caller knows to live.
    #[track_caller]
    pub fn expect_uuid(&self, entity: EntityId) -> Uuid {
        let uuid = self.uuid(entity);
        uuid.unwrap_or_else(|| panic!("{entity:?} is asked for its UUID after it is gone"))
    }
    pub fn find_by_uuid(&self, uuid: Uuid) -> Option<EntityId> {
        self.by_uuid.get(&uuid).copied()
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
        self.by_uuid.len()
    }
    pub fn slot_count(&self) -> usize {
        self.slots.len()
    }
    pub fn free_count(&self) -> usize {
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
            slot.uuid.map(|_| EntityId {
                index,
                generation: slot.generation,
            })
        };
        (0..).zip(&self.slots).filter_map(living).collect()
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
        }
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
    }

    /// Takes the saved entities; the seed, the machine and the visited count stay as they are now.
    pub(super) fn restore(&mut self, saved: &Self) {
        *self = Self {
            seed: self.seed,
            local_peer: self.local_peer,
            visited: self.visited.clone(),
            ..saved.clone()
        };
    }

    pub(super) fn clear(&mut self) {
        self.slots
            .iter_mut()
            .filter(|slot| slot.uuid.is_some())
            .for_each(Self::release);
        self.living.fill(0);
        self.free = (0..)
            .zip(&self.slots)
            .map(|(index, _)| Reverse(index))
            .collect();
        self.by_uuid.clear();
    }
}
