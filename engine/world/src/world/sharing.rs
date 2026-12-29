//! Which entities all machines of a multiplayer game share, and what only the host may do with them. A rule runs on
//! every machine, so what it asks for on a machine that joined comes from the host too.

use std::any::Any;
use std::collections::{BTreeMap, BTreeSet};

use super::World;
use crate::components::{BoneSocket, ChildOf, NetKey, Replicated, Transform, Visibility};
use crate::entity::EntityId;
use crate::pool::AnyPool;
use crate::prefab::PendingSpawn;
use plana_core::bits::{BitReader, BitWriter};
use plana_core::error::Result;
use plana_core::reflect::{FieldDecider, FieldFilter, FieldInfo, Reflect, TypeInfo};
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

/// A field of a component or a game resource, as another machine sent it.
pub struct PeerValue<'a> {
    /// In `TypeInfo::fields`.
    pub field: usize,
    pub bytes: &'a [u8],
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum PeerEdit {
    Stored,
    /// Nothing changed: a value is not one that the field may hold.
    DoesNotFit,
    /// Nothing changed: the parent it names, or a component it needs, is not here yet.
    Waits,
}

/// Checks each value as one from a file is checked.
pub(crate) fn unpack_checked<T: Reflect>(mut value: T, sent: &[PeerValue]) -> Option<T> {
    for each in sent {
        value.unpack_field(each.field, &mut BitReader::new(each.bytes))?;
        let stored = value.read_field(each.field, FieldFilter::All);
        T::info().fields[each.field].check(&stored).ok()?;
    }
    Some(value)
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
                .iter()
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
        let entity = self.entities.expect_uuid(entity);
        self.kept_last_values
            .get_or_insert_default()
            .push(LastValues { entity, values });
    }

    /// Makes an instance without the entities that are gone on the other machine, whose places in the prefab `is_gone`
    /// tells. What is shared and hung on one of those stays, without a parent.
    pub fn spawn_from_peer(
        &mut self,
        key: &NetKey,
        spawn: PendingSpawn,
        is_gone: impl Fn(usize, Uuid) -> bool,
    ) -> Result<()> {
        let made = self.spawn_prefab_at_runtime(spawn)?;
        for &entity in &made {
            if self.must_be_shared(entity) {
                self.share_with_peers(key, entity);
            }
        }
        let gone: Vec<_> = made
            .iter()
            .enumerate()
            .filter(|&(place, &entity)| is_gone(place, self.entities.expect_uuid(entity)))
            .map(|(_, &entity)| entity)
            .collect();
        for &entity in &made {
            let hangs_on_gone = self
                .parent_of(entity)
                .is_some_and(|parent| gone.contains(&parent));
            if hangs_on_gone && !gone.contains(&entity) && self.has::<Replicated>(entity) {
                self.remove::<ChildOf>(entity);
            }
        }
        for entity in gone {
            self.despawn(entity);
        }
        Ok(())
    }

    /// Whether `edit_from_peer` would take the values, apart from the component rules and the parent.
    pub fn fits_from_peer(&self, entity: EntityId, component: &str, sent: &[PeerValue]) -> bool {
        self.pool_by_name(component)
            .is_some_and(|pool| pool.with_peer_values(entity, sent).is_some())
    }

    /// Of the components that another machine adds to an entity and removes from it, those that must wait for the
    /// entity to keep the component rules, each with the component that it waits for.
    pub fn find_held_back(
        &self,
        entity: EntityId,
        mut added: BTreeSet<&'static str>,
        mut removed: BTreeSet<&'static str>,
    ) -> BTreeMap<&'static str, &'static str> {
        let present = self.component_names(entity);
        added.retain(|name| !present.contains(name));
        let mut held_back = BTreeMap::new();
        loop {
            let after: BTreeSet<_> = present
                .iter()
                .filter(|name| !removed.contains(*name))
                .chain(&added)
                .copied()
                .collect();
            let Some((name, waits_for)) = after
                .iter()
                .filter_map(|&name| self.pool_by_name(name))
                .find_map(|pool| {
                    let info = pool.info();
                    let lacking = info
                        .required_components
                        .iter()
                        .filter(|&required| !after.contains(required))
                        .find_map(|&required| {
                            if added.contains(info.name) {
                                Some((info.name, required))
                            } else {
                                removed.contains(required).then_some((required, info.name))
                            }
                        });
                    let conflicting = || {
                        let others = info.conflicting_components.iter();
                        others
                            .filter(|&other| after.contains(other))
                            .find_map(|&other| {
                                if added.contains(info.name) {
                                    Some((info.name, other))
                                } else {
                                    added.contains(other).then_some((other, info.name))
                                }
                            })
                    };
                    lacking.or_else(conflicting)
                })
            else {
                return held_back;
            };
            added.remove(name);
            removed.remove(name);
            held_back.insert(name, waits_for);
        }
    }

    /// Writes the values that another machine decides, and adds the component when it is missing.
    pub fn edit_from_peer(
        &mut self,
        _key: &NetKey,
        entity: EntityId,
        component: &str,
        sent: &[PeerValue],
    ) -> PeerEdit {
        let Some(&place) = self.pools_by_name.get(component) else {
            return PeerEdit::DoesNotFit;
        };
        let pool = self.pools.at(place);
        if !self.entities.is_alive(entity) || (pool.is_owned() && !pool.contains(entity)) {
            return PeerEdit::DoesNotFit;
        }
        let Some(value) = pool.with_peer_values(entity, sent) else {
            return PeerEdit::DoesNotFit;
        };
        if let Some(link) = <dyn Any>::downcast_ref::<ChildOf>(&*value)
            && let Some(parent) = link.parent
            && self.check_parent(entity, parent.id).is_err()
        {
            return PeerEdit::Waits;
        }
        self.pools.at_mut(place).store(entity, value);
        self.after_change(place, entity);
        PeerEdit::Stored
    }

    pub fn remove_from_peer(&mut self, _key: &NetKey, entity: EntityId, component: &str) {
        if let Some(&place) = self.pools_by_name.get(component)
            && self.entities.is_alive(entity)
        {
            self.pools.at_mut(place).remove(entity);
            self.after_change(place, entity);
        }
    }

    /// Of every game resource, by name.
    pub fn game_resource_types(&self) -> Vec<&'static TypeInfo> {
        let mut types: Vec<_> = self.game_resources.iter().map(|slot| slot.info).collect();
        types.sort_by_key(|info| info.name);
        types
    }
    /// Writes a field that has a `FieldInfo::replication`.
    pub fn pack_resource_field(&self, resource: &str, field: usize, writer: &mut BitWriter) {
        if let Some(slot) = self.find_game_resource(resource) {
            (slot.pack_field)(self, field, writer);
        }
    }
    /// Whether the values fit; nothing changes when one does not.
    pub fn edit_resource_from_peer(
        &mut self,
        _key: &NetKey,
        resource: &str,
        sent: &[PeerValue],
    ) -> bool {
        self.find_game_resource(resource)
            .map(|slot| slot.edit_from_peer)
            .is_some_and(|edit| edit(self, sent).is_some())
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
