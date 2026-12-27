//! Which entities all machines of a multiplayer game share, and what only the host may do with them. A rule runs on
//! every machine, so what it asks for on a machine that joined comes from the host too.

use super::World;
use crate::components::{BoneSocket, ChildOf, NetKey, Replicated, Transform, Visibility};
use crate::entity::EntityId;
use crate::pool::AnyPool;
use crate::prefab::PendingSpawn;
use plana_core::bits::BitWriter;
use plana_core::error::Result;
use plana_core::reflect::{FieldDecider, FieldInfo, Reflect as _};
use plana_core::uuid::Uuid;

/// These go along with an entity that is shared for another reason: a rock that has a place needs no sharing.
const PLACEMENT: [&str; 4] = [
    Transform::NAME,
    ChildOf::NAME,
    BoneSocket::NAME,
    Visibility::NAME,
];

/// The host-decided fields of an entity as they were when it was despawned, so that the others see what ended it.
pub struct LastValues {
    pub entity: Uuid,
    pub values: Vec<LastValue>,
}
pub struct LastValue {
    pub field: &'static FieldInfo,
    pub bits: BitWriter,
}

pub(super) fn can_share(pool: &dyn AnyPool) -> bool {
    pool.can_share() && !PLACEMENT.contains(&pool.info().name)
}

impl World {
    pub(super) fn must_be_shared(&self, entity: EntityId) -> bool {
        self.has::<Replicated>(entity)
            || self
                .sharing_pools
                .iter()
                .any(|&place| self.pools.at(place).shares(entity))
    }

    /// Shares the entity, and what the game spawned above it: the others can only make a spawned prefab from its root.
    pub fn share_with_peers(&mut self, _key: &NetKey, entity: EntityId) {
        let mut next = Some(entity);
        while let Some(entity) = next
            && self.entities.is_alive(entity)
            && !self.has::<Replicated>(entity)
        {
            self.insert(entity, Replicated::default());
            next = self.parent_of(entity).filter(|&parent| {
                self.is_spawned_at_runtime(entity) && self.is_spawned_at_runtime(parent)
            });
        }
    }

    /// Shares every entity that all machines must see.
    pub fn share_all_with_peers(&mut self, key: &NetKey) {
        for index in 0..self.sharing_pools.len() {
            let pool = self.pools.at(self.sharing_pools[index]);
            let new: Vec<_> = pool
                .members()
                .dense()
                .iter()
                .copied()
                .filter(|&entity| !self.has::<Replicated>(entity) && pool.shares(entity))
                .collect();
            for entity in new {
                self.share_with_peers(key, entity);
            }
        }
    }

    /// From now until `take_last_values`, notes the last values of every shared entity that is despawned.
    pub fn keep_last_values(&mut self, _key: &NetKey) {
        self.kept_last_values = Some(Vec::new());
    }
    pub fn take_last_values(&mut self, _key: &NetKey) -> Vec<LastValues> {
        self.kept_last_values.take().unwrap_or_default()
    }
    pub(super) fn note_last_values(&mut self, entity: EntityId) {
        if self.kept_last_values.is_none() || !self.has::<Replicated>(entity) {
            return;
        }
        let mut values = Vec::new();
        for pool in self.pools.iter().filter(|pool| pool.contains(entity)) {
            for (index, field) in pool.info().fields.iter().enumerate() {
                if field
                    .replication
                    .is_some_and(|rule| rule.decided_by == FieldDecider::Host)
                {
                    let mut bits = BitWriter::default();
                    pool.pack_field(entity, index, &mut bits);
                    values.push(LastValue { field, bits });
                }
            }
        }
        let entity = self.entities.uuid(entity).unwrap_or_default();
        self.kept_last_values
            .get_or_insert_default()
            .push(LastValues { entity, values });
    }

    pub fn spawn_from_peer(&mut self, _key: &NetKey, spawn: PendingSpawn) -> Result<()> {
        self.spawn_prefab_at_runtime(spawn).map(|_| ())
    }

    pub(super) fn is_left_to_host(&self, entity: EntityId) -> bool {
        !self.entities.is_host() && self.has::<Replicated>(entity)
    }
    /// Only the host adds and removes the shared components of a shared entity; everyone may write their values.
    pub(super) fn is_edit_left_to_host(
        &self,
        entity: EntityId,
        component: &str,
        adds: bool,
    ) -> bool {
        self.is_left_to_host(entity)
            && self.pool_by_name(component).is_some_and(|pool| {
                pool.info().has_replicated_field() && pool.contains(entity) != adds
            })
    }
}
