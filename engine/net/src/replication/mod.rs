//! Keeps the replicated entities and game resources of one scene the same on every machine.

mod item;
mod messages;
mod receiver;
mod sender;

use std::collections::{BTreeMap, BTreeSet, VecDeque};
use std::rc::Rc;

use plana_core::bits::{BitReader, BitWriter, bits_for};
use plana_core::uuid::Uuid;
use plana_world::components::{NET_WRITE, Replicated, RuntimeSpawned, Transform};
use plana_world::entity::EntityId;
use plana_world::pool::AnyPool;
use plana_world::prefab::{PendingSpawn, Prefab, SpawnOptions};
use plana_world::world::entities::HOST_PEER;
use plana_world::world::events::PackedMessage;
use plana_world::world::{LastValues, PeerEdit, PeerValue, World};
use rustc_hash::FxHashMap;

use crate::connection::{Connection, MAX_STATE_BYTES, ReceivedState, StateDelivery};
use crate::replicated_types::{Group, GroupKind, ReplicatedTypes};
use crate::traffic::{ComponentTraffic, TrafficCount};
use item::{
    InstanceOrigin, ItemAnnouncement, ReceivedField, ReceivedItem, SharedItem, is_present,
    read_value, write_value,
};
use messages::TickMessages;
use receiver::Receiver;
use sender::Sender;

/// Leaves room in a packet for what comes with it.
const LARGEST_FAREWELL_BITS: usize = MAX_STATE_BYTES * 4;

/// About five seconds: what a rule makes on every machine is there by then.
const TRIES_UNTIL_MISSED: u32 = 600;

/// What to do with the fields that the owner of an entity decides.
#[derive(Clone, Copy, PartialEq, Eq)]
enum OwnerFields {
    Include,
    Skip,
}

/// What to do with the entities that another machine despawned.
#[derive(Clone, Copy, PartialEq, Eq)]
enum Leaving {
    Despawn,
    Keep,
}

/// An instance of a prefab that the game spawned on the host.
struct SpawnedInstance {
    origin: InstanceOrigin,
    /// In the order of the prefab, the root first.
    entities: Vec<Uuid>,
}

struct PeerLink {
    sender: Sender,
    receiver: Receiver,
    /// Each waits for the state of its tick.
    messages: VecDeque<TickMessages>,
}

/// Values of some fields of one group.
type GroupValues<'a> = (&'a Group, Vec<(u32, &'a BitWriter)>);

fn removes_component(group: &Group, sent: &[(u32, &BitWriter)]) -> bool {
    sent.first().is_some_and(|&(field, presence)| {
        group.presence_field() == Some(field) && !is_present(presence)
    })
}

/// The host tells everyone about all shared entities. The machine that owns an entity decides its owner fields: it
/// tells the host, which passes them on. A machine that joined knows only the host.
pub struct WorldReplication {
    types: Rc<ReplicatedTypes>,
    scene_serial: u32,
    local_peer: u32,
    items: BTreeMap<u32, SharedItem>,
    /// Of the entities, and under `None` of the game resources.
    net_ids: FxHashMap<Option<Uuid>, u32>,
    next_net_id: u32,
    /// On the host, by their roots.
    instances: BTreeMap<Uuid, SpawnedInstance>,
    /// The root of the instance that an entity was spawned with.
    root_of: FxHashMap<Uuid, Uuid>,
    /// On a machine that joined: the entities the host handed to it, with the number of the hand-over.
    handed_over: FxHashMap<Uuid, u32>,
    peers: BTreeMap<u32, PeerLink>,
    /// The messages of other machines in this tick, each with the peer that sent it.
    delivered: Vec<(u32, PackedMessage)>,
    traffic: TrafficCount,
    /// Of the entities that were despawned here since the last `collect`.
    ended: Vec<LastValues>,
    /// Components that wait for one that no machine sends, so that each pair is logged once.
    reported: BTreeSet<(&'static str, &'static str)>,
    scratch: BitWriter,
}

impl WorldReplication {
    /// `scene_serial` tells the packets of this scene from those of the scenes before it.
    pub fn new(world: &World, scene_serial: u32) -> Self {
        let types = Rc::new(ReplicatedTypes::new(world));
        Self {
            traffic: TrafficCount::new(types.clone()),
            types,
            scene_serial,
            local_peer: world.entities().local_peer(),
            items: BTreeMap::new(),
            net_ids: FxHashMap::default(),
            next_net_id: 1,
            instances: BTreeMap::new(),
            root_of: FxHashMap::default(),
            handed_over: FxHashMap::default(),
            peers: BTreeMap::new(),
            delivered: Vec::new(),
            ended: Vec::new(),
            reported: BTreeSet::new(),
            scratch: BitWriter::default(),
        }
    }

    /// Peer numbers are never used twice. On a machine that joined, the only peer is `HOST_PEER`.
    pub fn add_peer(&mut self, peer: u32) {
        assert!(
            peer != self.local_peer && (self.local_peer == HOST_PEER || peer == HOST_PEER),
            "peer {} cannot talk to peer {peer}",
            self.local_peer
        );
        let mut sender = Sender::new(self.types.clone(), peer, self.scene_serial);
        for (&net_id, item) in &self.items {
            sender.add(net_id, item.announcement.entity);
        }
        let link = PeerLink {
            sender,
            receiver: Receiver::new(self.types.clone(), self.scene_serial),
            messages: VecDeque::new(),
        };
        self.peers.insert(peer, link);
    }
    pub fn remove_peer(&mut self, peer: u32) {
        self.peers.remove(&peer);
    }

    /// What a machine that joined took out of its world, as nobody there is near it, and what is back in it.
    pub fn note_level_of(&mut self, peer: u32, parked: &[Uuid], back: &[Uuid]) {
        let Some(to) = self.peers.get_mut(&peer) else {
            return;
        };
        let net_id_of = |&id: &Uuid| self.net_ids.get(&Some(id)).copied();
        for id in parked {
            to.sender.note_parked(*id, net_id_of(id));
        }
        for id in back {
            to.sender.note_back(*id, net_id_of(id));
        }
    }
    /// On a machine that joined: the host had despawned the entity while it was parked here.
    pub fn forget_received(&mut self, entity: Uuid) {
        for from in self.peers.values_mut() {
            let items = &mut from.receiver.items;
            items.retain(|_, item| {
                let known = item.announcement.as_ref();
                known.is_none_or(|known| known.entity != Some(entity))
            });
        }
    }

    /// At any time, also while no tick runs. `None` means the peer does not speak the same protocol.
    #[must_use]
    pub fn receive(&mut self, peer: u32, state: &ReceivedState) -> Option<()> {
        match self.peers.get_mut(&peer) {
            Some(from) => from.receiver.receive(state),
            None => Some(()),
        }
    }
    pub fn note_delivery(&mut self, peer: u32, delivery: StateDelivery) {
        if let Some(to) = self.peers.get_mut(&peer) {
            to.sender.note_delivery(delivery);
        }
    }

    // What this machine tells the others

    /// After a tick: `collect` once, then `send_to` for each peer.
    pub fn collect(&mut self, world: &mut World) {
        self.items.values_mut().for_each(|item| item.seen = false);
        if world.entities().is_host() {
            self.collect_resources(world);
            self.note_instances(world);
        }
        let world = &*world;
        let types = self.types.clone();
        let pools: Vec<_> = types
            .groups()
            .iter()
            .filter(|group| group.kind != GroupKind::Resource)
            .filter_map(|group| Some((group, world.pool_by_name(group.info.name)?)))
            .collect();
        for (entity, shared) in &world.query::<(EntityId, &Replicated)>() {
            self.collect_entity(world, &pools, entity, shared.owner_peer);
        }
        let unseen: Vec<_> = self
            .items
            .values()
            .filter(|item| !item.seen)
            .filter_map(|item| item.announcement.entity)
            .collect();
        for id in unseen {
            // It goes on when somebody comes near it. Until then nothing changes it.
            if world.entities().is_parked(id) {
                continue;
            }
            if find_replicated(world, id).is_none() {
                self.end_item(id);
                self.handed_over.remove(&id);
            } else {
                self.forget_item(id);
            }
        }
        self.ended.clear();
    }

    pub fn send_to(&mut self, peer: u32, tick: u64, connection: &mut Connection) {
        if let Some(to) = self.peers.get_mut(&peer) {
            to.sender
                .send(&self.items, tick, connection, &mut self.traffic);
        }
    }
    /// The values sent since the last call, by component, the largest first.
    pub fn take_traffic(&mut self) -> Vec<ComponentTraffic> {
        self.traffic.take()
    }

    fn add_item(&mut self, announcement: ItemAnnouncement) -> SharedItem {
        self.net_ids.insert(announcement.entity, self.next_net_id);
        for to in self.peers.values_mut() {
            to.sender.add(self.next_net_id, announcement.entity);
        }
        self.next_net_id += 1;
        SharedItem {
            announcement,
            ..SharedItem::default()
        }
    }
    fn take_item(&mut self, entity: Option<Uuid>) -> Option<SharedItem> {
        self.items.remove(self.net_ids.get(&entity)?)
    }
    fn put_item(&mut self, mut item: SharedItem) {
        item.seen = true;
        self.items
            .insert(self.net_ids[&item.announcement.entity], item);
    }

    /// Whoever joins later makes a spawned instance from its prefab, so the host keeps what became of its entities.
    fn note_instances(&mut self, world: &mut World) {
        let spawned = world.query::<(EntityId, &Prefab, &Replicated, &RuntimeSpawned)>();
        let new: Vec<_> = spawned
            .iter()
            .filter_map(|(entity, made, ..)| {
                Some((entity, world.entities().uuid(entity)?, made.path.clone()))
            })
            .filter(|(_, root, _)| !self.instances.contains_key(root))
            .collect();
        for (entity, root, prefab) in new {
            // One from a saved game may be of a prefab that was not read in this run.
            if let Err(error) = world.load_prefab(&prefab) {
                log::error!("whoever joins cannot get all of an instance: {error}");
            }
            let mut entities = vec![root];
            entities.extend(world.prefab_instance_members(entity));
            let is_gone = |id: &Uuid| world.entities().find_by_uuid(*id).is_none();
            let origin = InstanceOrigin {
                prefab,
                root,
                gone: entities.iter().map(is_gone).collect(),
            };
            self.root_of.extend(entities.iter().map(|&id| (id, root)));
            self.instances
                .insert(root, SpawnedInstance { origin, entities });
        }
    }

    /// What an entity is made from: the root brings its whole instance along. Once it is gone, each of the others does.
    fn origin_to_announce(&self, id: Uuid) -> Option<InstanceOrigin> {
        let origin = &self.instances.get(self.root_of.get(&id)?)?.origin;
        (origin.root == id || origin.gone[0]).then(|| origin.clone())
    }

    fn note_end_in_instance(&mut self, id: Uuid) {
        let Some(root) = self.root_of.get(&id) else {
            return;
        };
        let Some(instance) = self.instances.get_mut(root) else {
            return;
        };
        for (entity, is_gone) in instance.entities.iter().zip(&mut instance.origin.gone) {
            *is_gone |= *entity == id;
        }
        let is_root = *root == id;
        let entities = instance.entities.clone();
        let shared: Vec<_> = entities
            .iter()
            .copied()
            .filter(|&entity| self.net_ids.contains_key(&Some(entity)))
            .collect();
        if shared.is_empty() {
            self.instances.remove(&entities[0]);
            for entity in entities {
                self.root_of.remove(&entity);
            }
            return;
        }
        for entity in shared {
            let origin = self.origin_to_announce(entity);
            if let Some(item) = self
                .net_ids
                .get(&Some(entity))
                .and_then(|net_id| self.items.get_mut(net_id))
            {
                item.announcement.origin = origin;
                if is_root {
                    item.announce_again();
                }
            }
        }
    }

    fn remove_item(&mut self, id: Uuid) -> Option<(u32, SharedItem)> {
        let net_id = self.net_ids.remove(&Some(id))?;
        Some((net_id, self.items.remove(&net_id)?))
    }
    /// The entity is gone, and the others learn that.
    fn end_item(&mut self, id: Uuid) {
        if let Some((net_id, item)) = self.remove_item(id) {
            let farewell = self.write_farewell(&item);
            for to in self.peers.values_mut() {
                to.sender.remove(net_id, id, &farewell);
            }
        }
        self.note_end_in_instance(id);
    }
    /// The entity lives on, but this machine has nothing more to say about it.
    fn forget_item(&mut self, id: Uuid) {
        if let Some((net_id, _)) = self.remove_item(id) {
            for to in self.peers.values_mut() {
                to.sender.forget(net_id);
            }
        }
    }

    /// The last values that the others have not been told.
    fn write_farewell(&self, item: &SharedItem) -> BitWriter {
        let mut farewell = BitWriter::default();
        let last = self
            .ended
            .iter()
            .find(|last| Some(last.entity) == item.announcement.entity);
        for value in last.iter().flat_map(|last| &last.values) {
            let found = (0..self.types.field_count()).find(|&field| {
                let info = self.types.group_of(field).info;
                self.types
                    .field(field)
                    .index
                    .is_some_and(|index| std::ptr::eq(&raw const info.fields[index], value.field))
            });
            if let Some(field) = found
                && item
                    .fields
                    .get(&field)
                    .is_none_or(|told| told.value != value.bits)
                && farewell.bit_count() + value.bits.bit_count() < LARGEST_FAREWELL_BITS
            {
                farewell.write_bool(true);
                farewell.write_bits(field.into(), bits_for(self.types.field_count().into()));
                write_value(&mut farewell, &value.bits);
            }
        }
        farewell.write_bool(false);
        farewell
    }

    fn collect_entity(
        &mut self,
        world: &World,
        pools: &[(&Group, &dyn AnyPool)],
        entity: EntityId,
        owner_peer: u32,
    ) {
        let Some(id) = world.entities().uuid(entity) else {
            return;
        };
        let is_host = world.entities().is_host();
        let steers = owner_peer == self.local_peer;
        let handed = self.handed_over.get(&id).copied();
        if !is_host && (!steers || handed.is_none()) {
            return;
        }
        let known = self.take_item(Some(id));
        let is_new = known.is_none();
        let mut item = known.unwrap_or_else(|| {
            self.add_item(ItemAnnouncement {
                entity: Some(id),
                origin: self.origin_to_announce(id),
                epoch: handed.unwrap_or_default(),
            })
        });
        let teleport_serial = teleport_serial(world, entity);
        if is_host {
            let host_moved_it = !steers && item.teleport_serial != teleport_serial;
            if is_new || item.owner.peer != owner_peer || host_moved_it {
                self.read_fields(pools, entity, &mut item, OwnerFields::Include);
                hand_over(&self.types, &mut item, owner_peer);
            }
        } else if is_new {
            item.owner.peer = self.local_peer;
        }
        let owner_fields = if steers {
            OwnerFields::Include
        } else {
            OwnerFields::Skip
        };
        self.read_fields(pools, entity, &mut item, owner_fields);
        item.teleport_serial = teleport_serial;
        self.put_item(item);
    }

    fn read_fields(
        &mut self,
        pools: &[(&Group, &dyn AnyPool)],
        entity: EntityId,
        item: &mut SharedItem,
        owner_fields: OwnerFields,
    ) {
        let bits = &mut self.scratch;
        for (group, pool) in pools {
            let is_here = pool.contains(entity);
            if let Some(field) = group.presence_field()
                && (is_here || item.fields.contains_key(&field))
            {
                bits.clear();
                bits.write_bool(is_here);
                item.set_field(field, bits);
            }
            if !is_here {
                continue;
            }
            for field in group.fields.clone() {
                if let Some(index) = self.types.field(field).index
                    && (owner_fields == OwnerFields::Include || !self.types.is_owner_decided(field))
                {
                    bits.clear();
                    pool.pack_field(entity, index, bits);
                    item.set_field(field, bits);
                }
            }
        }
    }

    fn collect_resources(&mut self, world: &World) {
        let mut item = self
            .take_item(None)
            .unwrap_or_else(|| self.add_item(ItemAnnouncement::default()));
        for group in self.types.groups() {
            if group.kind != GroupKind::Resource {
                continue;
            }
            for field in group.fields.clone() {
                if let Some(index) = self.types.field(field).index {
                    self.scratch.clear();
                    world.pack_resource_field(group.info.name, index, &mut self.scratch);
                    item.set_field(field, &self.scratch);
                }
            }
        }
        self.put_item(item);
    }

    // What the others told this machine

    /// At the start of a tick, before any system.
    pub fn apply_received(&mut self, world: &mut World) {
        for from in self.peers.values_mut() {
            from.receiver.advance_playback();
        }
        self.apply_items(world, Leaving::Despawn);
        if world.entities().is_host() {
            world.keep_last_values(&NET_WRITE);
        } else {
            world.share_all_with_peers(&NET_WRITE);
        }
    }

    /// At the end of every tick, before `collect` and before anything is drawn: the rules of the game ran here too, so
    /// what they wrote into a value that another machine decides is undone.
    pub fn restore_decisions(&mut self, world: &mut World) {
        self.apply_items(world, Leaving::Keep);
        self.ended.extend(world.take_last_values(&NET_WRITE));
    }

    fn apply_items(&mut self, world: &mut World, leaving: Leaving) {
        let peers: Vec<_> = self.peers.keys().copied().collect();
        for peer in peers {
            let Some(from) = self.peers.get_mut(&peer) else {
                continue;
            };
            let playback_tick = from.receiver.playback_tick();
            let mut items = std::mem::take(&mut from.receiver.items);
            items.retain(|_, item| {
                !(leaving == Leaving::Despawn && is_gone_now(world, item))
                    && self.apply_item(world, peer, playback_tick, item)
            });
            if let Some(from) = self.peers.get_mut(&peer) {
                from.receiver.items = items;
            }
        }
    }

    /// False once the peer has nothing more to say about the item.
    fn apply_item(
        &mut self,
        world: &mut World,
        peer: u32,
        playback_tick: f64,
        item: &mut ReceivedItem,
    ) -> bool {
        let is_host = world.entities().is_host();
        let Some(ItemAnnouncement { entity, epoch, .. }) = item.announcement else {
            return true;
        };
        let Some(id) = entity else {
            if !is_host {
                self.apply_resources(world, item);
            }
            return true;
        };
        if !is_host {
            let has_ended = |id| {
                let from = self.peers.get(&peer);
                from.is_some_and(|from| from.receiver.has_ended(id))
            };
            let Some(entity) = find_or_make(world, item, has_ended) else {
                return true;
            };
            take_lacking(world, &self.types, entity, item);
            self.apply_owner(world, entity, id, item);
            if owner_of(world, entity) == self.local_peer {
                // A place that came later says that another machine steers again; that news can come after it.
                let handed_over_by = item.owner.as_ref().map(|owner| owner.packet_number);
                item.track.clear_until(handed_over_by.unwrap_or(u32::MAX));
                self.apply_fields(world, entity, item, OwnerFields::Skip);
            } else {
                if let Some(place) = world.get::<Transform>(entity) {
                    item.track.advance(playback_tick, place);
                }
                self.apply_fields(world, entity, item, OwnerFields::Include);
                apply_track(world, entity, playback_tick, item);
            }
            return true;
        }
        let Some(entity) = find_replicated(world, id) else {
            return true;
        };
        let shared = self
            .net_ids
            .get(&Some(id))
            .and_then(|net_id| self.items.get_mut(net_id));
        let Some(shared) =
            shared.filter(|shared| shared.teleport_serial == teleport_serial(world, entity))
        else {
            return true; // the next `collect` hands it over
        };
        if owner_of(world, entity) != peer || shared.owner.epoch != epoch {
            return shared.owner.epoch < epoch;
        }
        for (&field, received) in &item.fields {
            if received.waiting && self.types.is_owner_decided(field) {
                shared.set_field(field, &received.value);
            }
        }
        if let Some(place) = world.get::<Transform>(entity) {
            item.track.advance(playback_tick, place);
        }
        self.apply_fields(world, entity, item, OwnerFields::Include);
        apply_track(world, entity, playback_tick, item);
        if let Some(shared) = self.items.get_mut(&self.net_ids[&Some(id)]) {
            shared.teleport_serial = teleport_serial(world, entity);
        }
        true
    }

    fn apply_owner(
        &mut self,
        world: &mut World,
        entity: EntityId,
        id: Uuid,
        item: &mut ReceivedItem,
    ) {
        let Some(owner) = item.owner.as_mut().filter(|owner| owner.waiting) else {
            return;
        };
        owner.waiting = false;
        let mut reader = BitReader::new(owner.value.bytes());
        let Some((owner_peer, epoch)) = read_owner(&mut reader) else {
            return;
        };
        if let Some(shared) = world.get_mut::<Replicated>(entity) {
            shared.owner_peer = owner_peer;
        }
        self.forget_item(id);
        self.handed_over.remove(&id);
        if owner_peer != self.local_peer {
            return;
        }
        self.handed_over.insert(id, epoch);
        if let Some(values) = read_taken_over(&mut reader, &self.types) {
            let types = self.types.clone();
            let sent: Vec<_> = types
                .groups()
                .iter()
                .map(|group| {
                    let values = values.range(group.fields.clone());
                    (
                        group,
                        values.map(|(&field, value)| (field, value)).collect(),
                    )
                })
                .filter(|(_, values): &GroupValues| !values.is_empty())
                .collect();
            self.apply_components(world, entity, &sent);
        }
    }

    fn apply_fields(
        &mut self,
        world: &mut World,
        entity: EntityId,
        item: &mut ReceivedItem,
        owner_fields: OwnerFields,
    ) {
        let mut scratch = std::mem::take(&mut self.scratch);
        let types = self.types.clone();
        let is_host = world.entities().is_host();
        let mut changes: Vec<(&Group, Vec<u32>)> = Vec::new();
        let mut next = 0;
        while let Some((&first, _)) = item.fields.range(next..).next() {
            let group = types.group_of(first);
            next = group.fields.end;
            // What the Transform is relative to changes together with the place that is shown.
            let mut received = item.fields.range(group.fields.clone());
            if received.any(|(&field, received)| {
                self.types.field(field).names_parent && !item.track.has_reached(received.tick)
            }) {
                continue;
            }
            // Packets overtake each other, so a value may come after the news that its component is gone.
            let is_removed = group
                .presence_field()
                .and_then(|field| item.fields.get(&field))
                .is_some_and(|presence| !is_present(&presence.value));
            let pool = world
                .pool_by_name(group.info.name)
                .filter(|pool| pool.contains(entity));
            let mut changed = Vec::new();
            for (&field, received) in item.fields.range_mut(group.fields.clone()) {
                let known = self.types.field(field);
                let is_decided_there = if self.types.is_owner_decided(field) {
                    owner_fields == OwnerFields::Include
                } else {
                    !is_host
                };
                if !is_decided_there
                    || known.transform_part.is_some()
                    || (is_removed && known.index.is_some())
                {
                    received.waiting = false;
                    continue;
                }
                let mut differs = || match (known.index, pool) {
                    (None, _) => is_present(&received.value) != pool.is_some(),
                    (Some(index), Some(pool)) => {
                        scratch.clear();
                        pool.pack_field(entity, index, &mut scratch);
                        scratch != received.value
                    }
                    (Some(_), None) => group.kind == GroupKind::Component,
                };
                if received.waiting || (!received.is_refused && differs()) {
                    changed.push(field);
                }
            }
            if !changed.is_empty() {
                changes.push((group, changed));
            }
        }
        self.scratch = scratch;
        if changes.is_empty() {
            return;
        }
        let sent: Vec<GroupValues> = changes
            .iter()
            .map(|(group, changed)| {
                let values = changed
                    .iter()
                    .map(|field| (*field, &item.fields[field].value));
                (*group, values.collect())
            })
            .collect();
        let edits = self.apply_components(world, entity, &sent);
        for ((_, changed), edit) in changes.iter().zip(edits) {
            if edit == PeerEdit::Waits {
                continue;
            }
            for field in changed {
                if let Some(received) = item.fields.get_mut(field) {
                    received.waiting = false;
                    received.is_refused |= edit == PeerEdit::DoesNotFit;
                }
            }
        }
    }

    /// What became of each group's values.
    fn apply_components(
        &mut self,
        world: &mut World,
        entity: EntityId,
        sent: &[GroupValues],
    ) -> Vec<PeerEdit> {
        let mut added = BTreeSet::new();
        let mut removed = BTreeSet::new();
        for (group, values) in sent {
            let name = group.info.name;
            let is_here = world
                .pool_by_name(name)
                .is_some_and(|pool| pool.contains(entity));
            if removes_component(group, values) {
                if is_here {
                    removed.insert(name);
                }
            } else if !is_here
                && group.kind == GroupKind::Component
                && world.fits_from_peer(entity, name, &self.peer_values(values))
            {
                added.insert(name);
            }
        }
        let held_back = if added.is_empty() && removed.is_empty() {
            BTreeMap::new()
        } else {
            world.find_held_back(entity, added, removed)
        };
        for (&name, &other) in &held_back {
            if !self.types.shares_component(other) && self.reported.insert((name, other)) {
                log::warn!(
                    "{name} of entity {}: another machine added or removed it, which the component rules do not allow \
                     here because of {other}; no machine tells the others about {other}, so change it on all of them",
                    world.entities().make_ref(entity).id
                );
            }
        }
        sent.iter()
            .map(|(group, values)| {
                if held_back.contains_key(group.info.name) {
                    PeerEdit::Waits
                } else {
                    self.apply_component(world, entity, group, values)
                }
            })
            .collect()
    }

    fn apply_component(
        &self,
        world: &mut World,
        entity: EntityId,
        group: &Group,
        sent: &[(u32, &BitWriter)],
    ) -> PeerEdit {
        let component = group.info.name;
        if removes_component(group, sent) {
            world.remove_from_peer(&NET_WRITE, entity, component);
            return PeerEdit::Stored;
        }
        let edit = world.edit_from_peer(&NET_WRITE, entity, component, &self.peer_values(sent));
        if edit == PeerEdit::DoesNotFit {
            log::warn!(
                "{component} of entity {}: another machine sent values that do not fit; they are ignored",
                world.entities().make_ref(entity).id
            );
        }
        edit
    }

    fn peer_values<'a>(&self, sent: &[(u32, &'a BitWriter)]) -> Vec<PeerValue<'a>> {
        let value = |&(field, value): &(u32, &'a BitWriter)| {
            Some(PeerValue {
                field: self.types.field(field).index?,
                bytes: value.bytes(),
            })
        };
        sent.iter().filter_map(value).collect()
    }

    fn apply_resources(&mut self, world: &mut World, item: &mut ReceivedItem) {
        for (&field, received) in &mut item.fields {
            let group = self.types.group_of(field);
            let known = self.types.field(field);
            let Some(index) = known.index.filter(|_| group.kind == GroupKind::Resource) else {
                continue;
            };
            let name = group.info.name;
            if !received.waiting {
                self.scratch.clear();
                world.pack_resource_field(name, index, &mut self.scratch);
                if received.is_refused || self.scratch == received.value {
                    continue;
                }
            }
            received.waiting = false;
            let sent = self.peer_values(&[(field, &received.value)]);
            if !world.edit_resource_from_peer(&NET_WRITE, name, &sent) {
                received.is_refused = true;
                log::warn!(
                    "{name}: the host sent a value that does not fit {}",
                    group.info.fields[index].key
                );
            }
        }
    }
}

/// A machine that enters a running game tells the host which entities its scene file made, and removes those that the
/// host answers with.
pub fn list_replicated(world: &World) -> Vec<Uuid> {
    let shared = world.query::<(EntityId, &Replicated)>();
    shared
        .iter()
        .filter_map(|(entity, _)| world.entities().uuid(entity))
        .collect()
}
pub fn find_missing(world: &World, entities: &[Uuid]) -> Vec<Uuid> {
    entities
        .iter()
        .copied()
        .filter(|&id| {
            world.entities().find_by_uuid(id).is_none() && !world.entities().is_parked(id)
        })
        .collect()
}

fn find_replicated(world: &World, id: Uuid) -> Option<EntityId> {
    world
        .entities()
        .find_by_uuid(id)
        .filter(|&entity| world.has::<Replicated>(entity))
}

fn owner_of(world: &World, entity: EntityId) -> u32 {
    world
        .get::<Replicated>(entity)
        .map_or(HOST_PEER, |shared| shared.owner_peer)
}

fn teleport_serial(world: &World, entity: EntityId) -> u32 {
    world
        .get::<Transform>(entity)
        .map_or(0, |transform| transform.teleport_serial)
}

fn hand_over(types: &ReplicatedTypes, item: &mut SharedItem, owner_peer: u32) {
    let owner = &mut item.owner;
    owner.peer = owner_peer;
    owner.epoch += 1;
    owner.version += 1;
    owner.for_others.clear();
    owner.for_others.write_unsigned(owner_peer.into());
    owner.for_others.write_unsigned(owner.epoch.into());
    owner.for_owner.clone_from(&owner.for_others);
    for (&field, shared) in &item.fields {
        if types.is_owner_decided(field) {
            owner.for_owner.write_bool(true);
            owner.for_owner.write_unsigned(field.into());
            write_value(&mut owner.for_owner, &shared.value);
        }
    }
    owner.for_owner.write_bool(false);
}

fn read_owner(reader: &mut BitReader) -> Option<(u32, u32)> {
    let mut read = || reader.read_unsigned_to(u32::MAX.into());
    Some((read()? as u32, read()? as u32))
}

/// The values that the new owner starts from.
fn read_taken_over(
    reader: &mut BitReader,
    types: &ReplicatedTypes,
) -> Option<BTreeMap<u32, BitWriter>> {
    let mut values = BTreeMap::new();
    while reader.read_bool()? {
        let field = reader.read_unsigned_to(u64::from(types.field_count()) - 1)?;
        values.insert(field as u32, read_value(reader)?);
    }
    Some(values)
}

/// Despawns the entity of an item that is leaving, once its last values were shown for a tick.
fn is_gone_now(world: &mut World, item: &mut ReceivedItem) -> bool {
    if !item.is_leaving {
        return false;
    }
    let entity = item
        .announcement
        .as_ref()
        .filter(|_| !world.entities().is_host())
        .and_then(|announcement| find_replicated(world, announcement.entity?));
    let Some(entity) = entity else {
        return true;
    };
    // A rule that already despawned it here has seen its end.
    let saw_end = item.showed_last_values
        || world
            .get::<Replicated>(entity)
            .is_some_and(|shared| shared.despawned_here);
    item.showed_last_values = true;
    if saw_end {
        world.despawn(entity);
    }
    saw_end
}

fn find_or_make(
    world: &mut World,
    item: &mut ReceivedItem,
    has_ended: impl Fn(Uuid) -> bool,
) -> Option<EntityId> {
    let ItemAnnouncement { entity, origin, .. } = item.announcement.as_ref()?;
    let id = (*entity)?;
    if world.entities().is_parked(id) {
        return None;
    }
    let is_missing = world.entities().find_by_uuid(id).is_none();
    if is_missing
        && !item.was_in_world
        && !item.is_leaving
        && let Some(origin) = origin
    {
        let spawn = PendingSpawn {
            prefab: origin.prefab.clone(),
            root: origin.root,
            options: SpawnOptions::default(),
        };
        let is_gone =
            |place: usize, id| origin.gone.get(place).is_some_and(|gone| *gone) || has_ended(id);
        if let Err(error) = world.spawn_from_peer(&NET_WRITE, spawn, is_gone) {
            log::error!("the host has an entity that cannot be made here: {error}");
            item.was_in_world = true;
        }
    }
    let Some(entity) = world.entities().find_by_uuid(id) else {
        item.tries_to_find += 1;
        if item.tries_to_find == TRIES_UNTIL_MISSED && !item.was_in_world {
            log::warn!(
                "the host shares entity {id}, which neither the scene nor a prefab makes here: spawn it from a prefab"
            );
        }
        return None;
    };
    item.was_in_world = true;
    world.share_with_peers(&NET_WRITE, entity);
    Some(entity)
}

/// The scene or the prefab may give the entity components that it has lost on the other machine.
fn take_lacking(world: &World, types: &ReplicatedTypes, entity: EntityId, item: &mut ReceivedItem) {
    for field in std::mem::take(&mut item.lacking) {
        let pool = world.pool_by_name(types.group_of(field).info.name);
        if pool.is_some_and(|pool| pool.contains(entity)) {
            let mut value = BitWriter::default();
            value.write_bool(false);
            item.fields.entry(field).or_insert(ReceivedField {
                value,
                packet_number: item.announced_by_packet,
                tick: 0,
                waiting: true,
                is_refused: false,
            });
        }
    }
}

fn apply_track(world: &mut World, entity: EntityId, playback_tick: f64, item: &mut ReceivedItem) {
    if let Some(mut transform) = world.get_mut::<Transform>(entity)
        && let Some(place) = item.track.shown(playback_tick, &transform)
    {
        transform.set(place);
    }
}
