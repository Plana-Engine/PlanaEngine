use std::collections::BTreeMap;
use std::collections::btree_map::Entry;
use std::rc::Rc;

use plana_core::asset_path::{self, PrefabPath, check_form};
use plana_core::bits::{BitReader, Packed, bits_for};
use plana_core::uuid::Uuid;

use super::item::{InstanceOrigin, ItemAnnouncement, ReceivedField, ReceivedItem, read_value};
use crate::connection::{MAX_STATE_BYTES, ReceivedState};
use crate::replicated_types::ReplicatedTypes;

/// How far the shown tick stays behind the newest one: long enough for a lost packet and an uneven network.
const PLAYBACK_DELAY_TICKS: f64 = 6.0;
const LARGEST_DRIFT_TICKS: f64 = 30.0;
const LARGEST_CORRECTION_PER_TICK: f64 = 0.1;
const CORRECTION_RATE: f64 = 0.05;

/// `Connection` drops packets that are older than this.
const OLDEST_PACKET_AGE: u32 = 256;

/// More than any game shares. A machine that sends more only fills the memory of this one.
const MOST_ITEMS: usize = 1 << 16;

struct EndedItem {
    packet_number: u32,
    entity: Option<Uuid>,
}

struct ItemNews {
    net_id: u32,
    is_removal: bool,
    /// Of a removal only the entity.
    announcement: Option<ItemAnnouncement>,
    lacking: Vec<u32>,
    fields: Vec<(u32, ReceivedField)>,
}

/// What one other machine said about its items. Packets are taken whenever they come, also while a level loads, and
/// wait here until the world takes them.
pub struct Receiver {
    types: Rc<ReplicatedTypes>,
    scene_serial: u32,
    pub items: BTreeMap<u32, ReceivedItem>,
    /// The packet that ended an item, kept until no earlier packet can come and bring it back.
    ended: BTreeMap<u32, EndedItem>,
    latest_tick: u64,
    /// The tick of the other machine whose places are shown now.
    playback_tick: Option<f64>,
}

impl Receiver {
    pub fn new(types: Rc<ReplicatedTypes>, scene_serial: u32) -> Self {
        Self {
            types,
            scene_serial,
            items: BTreeMap::new(),
            ended: BTreeMap::new(),
            latest_tick: 0,
            playback_tick: None,
        }
    }

    /// `None` means that no machine with the same game wrote it.
    #[must_use]
    pub fn receive(&mut self, state: &ReceivedState) -> Option<()> {
        let mut reader = BitReader::new(&state.bytes);
        if reader.read_unsigned()? != u64::from(self.scene_serial) {
            return Some(());
        }
        let tick = reader.read_unsigned()?;
        let mut news = Vec::new();
        while reader.read_bool()? {
            news.push(self.read_item(&mut reader, state.packet_number, tick)?);
        }
        self.playback_tick
            .get_or_insert(tick as f64 - PLAYBACK_DELAY_TICKS);
        self.latest_tick = self.latest_tick.max(tick);
        for item in news {
            self.take(item, state.packet_number);
        }
        if self.items.len() > MOST_ITEMS {
            return None;
        }
        self.ended.retain(|_, ended| {
            state.packet_number.saturating_sub(ended.packet_number) <= OLDEST_PACKET_AGE
        });
        Some(())
    }

    fn read_item(&self, reader: &mut BitReader, packet_number: u32, tick: u64) -> Option<ItemNews> {
        let field_count = self.types.field_count();
        let net_id = u32::unpack(reader, 0.0)?;
        let is_removal = reader.read_bool()?;
        let mut lacking = Vec::new();
        let announcement = if is_removal {
            Some(ItemAnnouncement {
                entity: Some(Uuid::unpack(reader, 0.0)?),
                ..ItemAnnouncement::default()
            })
        } else if reader.read_bool()? {
            Some(read_announcement(reader, &self.types, &mut lacking)?)
        } else {
            None
        };
        let mut fields = Vec::new();
        while reader.read_bool()? {
            let field = reader.read_bits(bits_for(field_count.into()))? as u32;
            if field > field_count {
                return None;
            }
            let received = ReceivedField {
                value: read_value(reader)?,
                packet_number,
                tick,
                waiting: true,
                is_refused: false,
            };
            fields.push((field, received));
        }
        Some(ItemNews {
            net_id,
            is_removal,
            announcement,
            lacking,
            fields,
        })
    }

    fn take(&mut self, news: ItemNews, packet_number: u32) {
        if self.ended.contains_key(&news.net_id) {
            return;
        }
        let item = self.items.entry(news.net_id).or_default();
        if news.is_removal {
            let entity = news.announcement.as_ref().and_then(|ended| ended.entity);
            let ended = EndedItem {
                packet_number,
                entity,
            };
            self.ended.insert(news.net_id, ended);
            item.is_leaving = true;
            item.announcement
                .get_or_insert_with(|| news.announcement.unwrap_or_default());
        } else if let Some(announcement) = news.announcement
            && item.announced_by_packet < packet_number
        {
            item.announced_by_packet = packet_number;
            item.announcement = Some(announcement);
            item.lacking = news.lacking;
        }
        for (field, received) in news.fields {
            take_field(&self.types, item, field, received);
        }
    }

    /// Whether the other machine despawned it a short while ago.
    pub fn has_ended(&self, entity: Uuid) -> bool {
        let mut ended = self.ended.values();
        ended.any(|ended| ended.entity == Some(entity))
    }

    pub fn latest_tick(&self) -> u64 {
        self.latest_tick
    }
    pub fn playback_tick(&self) -> f64 {
        self.playback_tick.unwrap_or_default()
    }
    /// One tick of this machine has passed.
    pub fn advance_playback(&mut self) {
        let Some(tick) = &mut self.playback_tick else {
            return;
        };
        *tick += 1.0;
        let behind = self.latest_tick as f64 - PLAYBACK_DELAY_TICKS - *tick;
        *tick += if behind.abs() > LARGEST_DRIFT_TICKS {
            behind
        } else {
            (behind * CORRECTION_RATE)
                .clamp(-LARGEST_CORRECTION_PER_TICK, LARGEST_CORRECTION_PER_TICK)
        };
    }
}

fn take_field(
    types: &ReplicatedTypes,
    item: &mut ReceivedItem,
    field: u32,
    received: ReceivedField,
) {
    if field == types.field_count() {
        if item
            .owner
            .as_ref()
            .is_none_or(|known| known.packet_number < received.packet_number)
        {
            item.owner = Some(received);
        }
        return;
    }
    let known = types.field(field);
    if let Some(part) = known.transform_part {
        let ReceivedField {
            value,
            packet_number,
            tick,
            ..
        } = &received;
        item.track
            .add(part, known.rule.precision, value, *packet_number, *tick);
    }
    let (packet_number, tick) = (received.packet_number, received.tick);
    match item.fields.entry(field) {
        Entry::Vacant(place) => {
            place.insert(received);
        }
        Entry::Occupied(mut place) => {
            if place.get().packet_number >= received.packet_number {
                return;
            }
            place.insert(received);
        }
    }
    if known.names_parent {
        item.track.note_new_parent(packet_number, tick);
    }
}

fn read_announcement(
    reader: &mut BitReader,
    types: &ReplicatedTypes,
    lacking: &mut Vec<u32>,
) -> Option<ItemAnnouncement> {
    let mut entity = None;
    if reader.read_bool()? {
        entity = Some(Uuid::unpack(reader, 0.0)?);
        for field in types.presence_fields() {
            if !reader.read_bool()? {
                lacking.push(field);
            }
        }
    }
    let origin = if reader.read_bool()? {
        Some(read_origin(reader)?)
    } else {
        None
    };
    Some(ItemAnnouncement {
        entity,
        origin,
        epoch: u32::unpack(reader, 0.0)?,
    })
}

fn read_origin(reader: &mut BitReader) -> Option<InstanceOrigin> {
    let path = String::unpack(reader, 0.0)?;
    check_form::<asset_path::Prefab>(&path).ok()?;
    let root = Uuid::unpack(reader, 0.0)?;
    let count = reader.read_unsigned_to(MAX_STATE_BYTES as u64 * 8)?;
    let gone = (0..count).map(|_| reader.read_bool());
    Some(InstanceOrigin {
        prefab: PrefabPath::from_text(path),
        root,
        gone: gone.collect::<Option<_>>()?,
    })
}
