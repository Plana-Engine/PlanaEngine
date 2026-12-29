use std::collections::{BTreeMap, BTreeSet};
use std::rc::Rc;

use plana_core::bits::{BitWriter, Packed, bits_for};
use plana_core::uuid::Uuid;
use rustc_hash::{FxHashMap, FxHashSet};

use super::item::{InstanceOrigin, ItemAnnouncement, SharedItem, is_present, write_value};
use crate::connection::{Connection, MAX_STATE_BYTES, StateDelivery};
use crate::replicated_types::ReplicatedTypes;
use crate::traffic::TrafficCount;

const MAX_PACKETS_PER_SEND: u32 = 8;
/// They say that no further field and no further item follows.
const CLOSING_BITS: usize = 2;

#[derive(Default)]
struct SentItem {
    /// The version of the announcement that arrived.
    announced: Option<u32>,
    /// 0 was never sent or was lost, as is a field that is missing here.
    owner_version: u32,
    versions: BTreeMap<u32, u32>,
}

/// What a packet told about one item.
#[derive(Clone, Copy)]
enum News {
    Announcement { version: u32 },
    Owner { version: u32 },
    Field { field: u32, version: u32 },
    Removal,
}

#[derive(Default)]
struct Draft {
    bits: BitWriter,
    records: Vec<(u32, News)>,
    has_open_item: bool,
}

impl Draft {
    fn has_room_for(&self, bit_count: usize) -> bool {
        self.bits.bit_count() + bit_count + CLOSING_BITS <= MAX_STATE_BYTES * 8
    }
    fn append(&mut self, written: &BitWriter) {
        self.bits.append(written.bytes(), written.bit_count());
    }
    fn end_item(&mut self) {
        if std::mem::take(&mut self.has_open_item) {
            self.bits.write_bool(false);
        }
    }
}

/// Tells one other machine about the items of this one. It remembers which version of each field that machine was sent,
/// sends what changed since, and sends the newest value again when a packet was lost.
pub struct Sender {
    types: Rc<ReplicatedTypes>,
    peer: u32,
    scene_serial: u32,
    /// The items that the other machine is told of.
    told: BTreeSet<u32>,
    /// What the other machine has out of its world, as nobody there is near it. It is told of these again once they are
    /// back.
    parked_there: FxHashSet<Uuid>,
    sent_items: FxHashMap<u32, SentItem>,
    removals_to_send: BTreeSet<u32>,
    /// What the removals that have not arrived yet say.
    farewells: BTreeMap<u32, BitWriter>,
    in_flight: BTreeMap<u32, Vec<(u32, News)>>,
    /// Where the next send starts, so that every item has its turn when they do not all fit.
    next_net_id: u32,
}

impl Sender {
    pub fn new(types: Rc<ReplicatedTypes>, peer: u32, scene_serial: u32) -> Self {
        Self {
            types,
            peer,
            scene_serial,
            told: BTreeSet::new(),
            parked_there: FxHashSet::default(),
            sent_items: FxHashMap::default(),
            removals_to_send: BTreeSet::new(),
            farewells: BTreeMap::new(),
            in_flight: BTreeMap::new(),
            next_net_id: 0,
        }
    }

    pub fn send(
        &mut self,
        items: &BTreeMap<u32, SharedItem>,
        tick: u64,
        connection: &mut Connection,
        traffic: &mut TrafficCount,
    ) {
        let mut draft = self.begin_packet(tick);
        self.write_removals(&mut draft);
        let mut packets_left = MAX_PACKETS_PER_SEND;
        let from = self.next_net_id;
        let told = std::mem::take(&mut self.told);
        let in_turn = told.range(from..).chain(told.range(..from));
        for (&net_id, item) in in_turn.filter_map(|net_id| items.get_key_value(net_id)) {
            let mut sent = self.sent_items.remove(&net_id).unwrap_or_default();
            let mut header = None;
            for (news, field, value) in self.list_changes(item, &sent) {
                let header = header.get_or_insert_with(|| self.write_header(net_id, item, &sent));
                let mut entry = BitWriter::default();
                entry.write_bool(true);
                entry.write_bits(field.into(), bits_for(self.types.field_count().into()));
                write_value(&mut entry, value);

                let header_bits = if draft.has_open_item {
                    0
                } else {
                    header.bit_count()
                };
                if !draft.has_room_for(entry.bit_count() + header_bits) {
                    let next = self.begin_packet(tick);
                    self.end_packet(std::mem::replace(&mut draft, next), connection);
                    packets_left -= 1;
                    if packets_left == 0 {
                        break;
                    }
                }
                sent.note(news);
                if !draft.has_open_item {
                    if !draft.has_room_for(entry.bit_count() + header.bit_count()) {
                        log::error!(
                            "a value of {} bytes in item {:?} is not replicated: at most about {MAX_STATE_BYTES} fit into \
                             a packet",
                            value.bytes().len(),
                            item.announcement.entity,
                        );
                        continue;
                    }
                    draft.append(header);
                    draft.has_open_item = true;
                    if sent.must_hear_of(item) {
                        let version = item.announcement_version;
                        draft.records.push((net_id, News::Announcement { version }));
                    }
                }
                draft.append(&entry);
                traffic.add(field, entry.bit_count());
                draft.records.push((net_id, news));
            }
            draft.end_item();
            self.sent_items.insert(net_id, sent);
            if packets_left == 0 {
                self.next_net_id = net_id;
                self.told = told;
                return;
            }
        }
        self.told = told;
        self.end_packet(draft, connection);
    }

    fn begin_packet(&self, tick: u64) -> Draft {
        let mut draft = Draft::default();
        draft.bits.write_unsigned(self.scene_serial.into());
        draft.bits.write_unsigned(tick);
        draft
    }

    fn end_packet(&mut self, mut draft: Draft, connection: &mut Connection) {
        draft.end_item();
        draft.bits.write_bool(false);
        let packet_number = connection.send_state(draft.bits.bytes());
        if !draft.records.is_empty() {
            self.in_flight.insert(packet_number, draft.records);
        }
    }

    fn write_removals(&mut self, draft: &mut Draft) {
        while let Some(&net_id) = self.removals_to_send.first() {
            let mut removal = BitWriter::default();
            removal.write_bool(true);
            removal.write_unsigned(net_id.into());
            removal.write_bool(true);
            let farewell = &self.farewells[&net_id];
            removal.append(farewell.bytes(), farewell.bit_count());
            if !draft.has_room_for(removal.bit_count()) {
                return;
            }
            draft.append(&removal);
            draft.records.push((net_id, News::Removal));
            self.removals_to_send.remove(&net_id);
        }
    }

    fn list_changes<'a>(
        &self,
        item: &'a SharedItem,
        sent: &SentItem,
    ) -> Vec<(News, u32, &'a BitWriter)> {
        let owner = &item.owner;
        let peer_steers = owner.peer == self.peer;
        let mut changes = Vec::new();
        if sent.owner_version != owner.version {
            let news = News::Owner {
                version: owner.version,
            };
            let value = if peer_steers {
                &owner.for_owner
            } else {
                &owner.for_others
            };
            changes.push((news, self.types.field_count(), value));
        }
        for (&field, shared) in &item.fields {
            let version = shared.version;
            let peer_decides = peer_steers && self.types.is_owner_decided(field);
            if !peer_decides && sent.versions.get(&field) != Some(&version) {
                changes.push((News::Field { field, version }, field, &shared.value));
            }
        }
        changes
    }

    fn write_header(&self, net_id: u32, item: &SharedItem, sent: &SentItem) -> BitWriter {
        let mut header = BitWriter::default();
        header.write_bool(true);
        header.write_unsigned(net_id.into());
        header.write_bool(false);
        let is_announced = sent.must_hear_of(item);
        header.write_bool(is_announced);
        if !is_announced {
            return header;
        }
        let ItemAnnouncement {
            entity,
            origin,
            epoch,
        } = &item.announcement;
        header.write_bool(entity.is_some());
        if let Some(entity) = entity {
            entity.pack(&mut header, 0.0);
            for field in self.types.presence_fields() {
                let presence = item.fields.get(&field);
                header.write_bool(presence.is_some_and(|presence| is_present(&presence.value)));
            }
        }
        header.write_bool(origin.is_some());
        if let Some(origin) = origin {
            write_origin(&mut header, origin);
        }
        header.write_unsigned((*epoch).into());
        header
    }

    pub fn note_delivery(&mut self, delivery: StateDelivery) {
        for (net_id, news) in self
            .in_flight
            .remove(&delivery.packet_number)
            .unwrap_or_default()
        {
            let sent = self.sent_items.get_mut(&net_id);
            match (news, delivery.arrived) {
                (News::Removal, true) => _ = self.farewells.remove(&net_id),
                (News::Removal, false) => _ = self.removals_to_send.insert(net_id),
                (News::Announcement { version }, true) => {
                    if let Some(sent) = sent {
                        sent.announced = sent.announced.max(Some(version));
                    }
                }
                (_, false) => {
                    if let Some(sent) = sent {
                        sent.note_lost(news);
                    }
                }
                _ => {}
            }
        }
    }

    pub fn add(&mut self, net_id: u32, entity: Option<Uuid>) {
        if entity.is_none_or(|entity| !self.parked_there.contains(&entity)) {
            self.told.insert(net_id);
        }
    }
    /// The other machine took the entity out of its world. `net_id` is `None` for one that is no item yet.
    pub fn note_parked(&mut self, entity: Uuid, net_id: Option<u32>) {
        self.parked_there.insert(entity);
        if let Some(net_id) = net_id {
            self.forget(net_id);
        }
    }
    pub fn note_back(&mut self, entity: Uuid, net_id: Option<u32>) {
        if self.parked_there.remove(&entity) {
            self.told.extend(net_id);
        }
    }

    /// The entity is gone. `farewell` holds the values it ended with. The other machine hears it as well when it was
    /// not told of the item: its own scene may have the entity.
    /// One that is out of the world there is asked for when it comes back.
    pub fn remove(&mut self, net_id: u32, entity: Uuid, farewell: &BitWriter) {
        self.forget(net_id);
        if self.parked_there.contains(&entity) {
            return;
        }
        let mut removal = BitWriter::default();
        entity.pack(&mut removal, 0.0);
        removal.append(farewell.bytes(), farewell.bit_count());
        self.farewells.insert(net_id, removal);
        self.removals_to_send.insert(net_id);
    }
    /// The entity lives on, but this machine has nothing more to say about it.
    pub fn forget(&mut self, net_id: u32) {
        self.told.remove(&net_id);
        self.sent_items.remove(&net_id);
    }
}

impl SentItem {
    fn must_hear_of(&self, item: &SharedItem) -> bool {
        self.announced < Some(item.announcement_version)
    }
    fn note(&mut self, news: News) {
        match news {
            News::Owner { version } => self.owner_version = version,
            News::Field { field, version } => _ = self.versions.insert(field, version),
            News::Announcement { .. } | News::Removal => {}
        }
    }
    fn note_lost(&mut self, news: News) {
        match news {
            News::Owner { version } if self.owner_version == version => self.owner_version = 0,
            News::Field { field, version } if self.versions.get(&field) == Some(&version) => {
                self.versions.remove(&field);
            }
            _ => {}
        }
    }
}

fn write_origin(writer: &mut BitWriter, origin: &InstanceOrigin) {
    writer.write_text(origin.prefab.as_str());
    origin.root.pack(writer, 0.0);
    writer.write_unsigned(origin.gone.len() as u64);
    for &is_gone in &origin.gone {
        writer.write_bool(is_gone);
    }
}
