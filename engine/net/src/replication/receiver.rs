use std::collections::BTreeMap;
use std::collections::btree_map::Entry;
use std::rc::Rc;

use plana_core::asset_path::{self, PrefabPath, check_form};
use plana_core::bits::{BitReader, Packed, bits_for};
use plana_core::uuid::Uuid;

use super::item::{ItemAnnouncement, ReceivedField, ReceivedItem, read_value};
use crate::connection::ReceivedState;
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

struct ItemNews {
    net_id: u32,
    is_removal: bool,
    announcement: Option<ItemAnnouncement>,
    fields: Vec<(u32, ReceivedField)>,
}

/// What one other machine said about its items. Packets are taken whenever they come, also while a level loads, and
/// wait here until the world takes them.
pub struct Receiver {
    types: Rc<ReplicatedTypes>,
    scene_serial: u32,
    pub items: BTreeMap<u32, ReceivedItem>,
    /// The packet that ended an item, kept until no earlier packet can come and bring it back.
    ended_by_packet: BTreeMap<u32, u32>,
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
            ended_by_packet: BTreeMap::new(),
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
            news.push(self.read_item(&mut reader, state.packet_number)?);
        }
        self.playback_tick
            .get_or_insert(tick as f64 - PLAYBACK_DELAY_TICKS);
        self.latest_tick = self.latest_tick.max(tick);
        for item in news {
            self.take(item, state.packet_number, tick);
        }
        if self.items.len() > MOST_ITEMS {
            return None;
        }
        self.ended_by_packet
            .retain(|_, ended| state.packet_number.saturating_sub(*ended) <= OLDEST_PACKET_AGE);
        Some(())
    }

    fn read_item(&self, reader: &mut BitReader, packet_number: u32) -> Option<ItemNews> {
        let field_count = self.types.field_count();
        let net_id = u32::unpack(reader, 0.0)?;
        let is_removal = reader.read_bool()?;
        let announcement = if !is_removal && reader.read_bool()? {
            Some(read_announcement(reader)?)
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
                waiting: true,
                is_refused: false,
            };
            fields.push((field, received));
        }
        Some(ItemNews {
            net_id,
            is_removal,
            announcement,
            fields,
        })
    }

    fn take(&mut self, news: ItemNews, packet_number: u32, tick: u64) {
        let has_ended = self.ended_by_packet.contains_key(&news.net_id);
        if news.is_removal {
            self.ended_by_packet
                .entry(news.net_id)
                .or_insert(packet_number);
        }
        if has_ended || (news.is_removal && !self.items.contains_key(&news.net_id)) {
            return;
        }
        let item = self.items.entry(news.net_id).or_default();
        if item.announcement.is_none() {
            item.announcement = news.announcement;
        }
        for (field, received) in news.fields {
            take_field(&self.types, item, field, received, tick);
        }
        item.is_leaving |= news.is_removal;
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
    tick: u64,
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
            ..
        } = &received;
        item.track
            .add(part, known.rule.precision, value, *packet_number, tick);
    }
    match item.fields.entry(field) {
        Entry::Vacant(place) => {
            place.insert(received);
        }
        Entry::Occupied(mut known) => {
            if known.get().packet_number < received.packet_number {
                known.insert(received);
            }
        }
    }
}

fn read_announcement(reader: &mut BitReader) -> Option<ItemAnnouncement> {
    let entity = if reader.read_bool()? {
        Some(Uuid::unpack(reader, 0.0)?)
    } else {
        None
    };
    let prefab = if reader.read_bool()? {
        let path = String::unpack(reader, 0.0)?;
        check_form::<asset_path::Prefab>(&path).ok()?;
        Some(PrefabPath::from_text(path))
    } else {
        None
    };
    Some(ItemAnnouncement {
        entity,
        prefab,
        epoch: u32::unpack(reader, 0.0)?,
    })
}
