use std::collections::BTreeMap;

use plana_core::asset_path::PrefabPath;
use plana_core::bits::{BitReader, BitWriter};
use plana_core::uuid::Uuid;

use crate::connection::MAX_STATE_BYTES;
use crate::transform_track::TransformTrack;

/// The instance of a prefab that the game spawned and that an entity belongs to.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct InstanceOrigin {
    pub prefab: PrefabPath,
    pub root: Uuid,
    /// For each entity in the order of the prefab: whether the other machine no longer has it.
    pub gone: Vec<bool>,
}

/// How a machine learns which entity an item is, or that it has to make it.
#[derive(Clone, Debug, Default)]
pub struct ItemAnnouncement {
    /// `None` for the item that holds the game resources.
    pub entity: Option<Uuid>,
    /// `None` for an entity that comes with the scene, or with the root of its instance as long as that one lives.
    pub origin: Option<InstanceOrigin>,
    pub epoch: u32,
}

pub struct SharedField {
    /// In the form it travels in.
    pub value: BitWriter,
    /// Grows with every change, so a sender knows what the other side has not heard.
    pub version: u32,
}

/// Who steers an entity, as a field that every item has besides those of its components. The new owner also gets the
/// values it takes over from.
#[derive(Default)]
pub struct SharedOwner {
    pub peer: u32,
    /// Counts the changes of owner. What an earlier owner still has under way does not count any more.
    pub epoch: u32,
    pub for_owner: BitWriter,
    pub for_others: BitWriter,
    pub version: u32,
}

/// An entity as this machine tells the others about it, or the game resources. All connections share it.
#[derive(Default)]
pub struct SharedItem {
    pub announcement: ItemAnnouncement,
    /// Grows when also those must hear the announcement who know the last one.
    pub announcement_version: u32,
    pub owner: SharedOwner,
    pub fields: BTreeMap<u32, SharedField>,
    pub teleport_serial: u32,
    pub seen: bool,
}

impl SharedItem {
    pub fn set_field(&mut self, field: u32, value: &BitWriter) {
        let Some(known) = self.fields.get_mut(&field) else {
            let shared = SharedField {
                value: value.clone(),
                version: 1,
            };
            self.fields.insert(field, shared);
            return;
        };
        if known.value != *value {
            known.value.clone_from(value);
            known.version += 1;
        }
    }

    /// An announcement only travels together with a field.
    pub fn announce_again(&mut self) {
        self.announcement_version += 1;
        if let Some(mut field) = self.fields.first_entry() {
            field.get_mut().version += 1;
        }
    }
}

pub struct ReceivedField {
    pub value: BitWriter,
    pub packet_number: u32,
    /// Of the other machine.
    pub tick: u64,
    /// Not yet in the world.
    pub waiting: bool,
    /// Does not fit its field here, so the world keeps what it has.
    pub is_refused: bool,
}

/// An item of the other machine as far as it is known here.
#[derive(Default)]
pub struct ReceivedItem {
    pub announcement: Option<ItemAnnouncement>,
    pub announced_by_packet: u32,
    /// The components that the entity did not have there when it was announced, each as the number of its presence,
    /// until the entity is here.
    pub lacking: Vec<u32>,
    pub owner: Option<ReceivedField>,
    pub fields: BTreeMap<u32, ReceivedField>,
    pub track: TransformTrack,
    /// The entity was found or made here once. When it is missing later, it is not made again.
    pub was_in_world: bool,
    /// How often it was not here.
    pub tries_to_find: u32,
    /// The other machine despawned it. The rules here see its last values for one tick before it goes.
    pub is_leaving: bool,
    pub showed_last_values: bool,
}

/// With its length before it.
pub fn write_value(writer: &mut BitWriter, value: &BitWriter) {
    writer.write_unsigned(value.bit_count() as u64);
    writer.append(value.bytes(), value.bit_count());
}

pub fn read_value(reader: &mut BitReader) -> Option<BitWriter> {
    let mut left = reader.read_unsigned_to(MAX_STATE_BYTES as u64 * 8)? as u32;
    let mut value = BitWriter::default();
    while left > 0 {
        let taken = left.min(64);
        value.write_bits(reader.read_bits(taken)?, taken);
        left -= taken;
    }
    Some(value)
}

pub fn is_present(presence: &BitWriter) -> bool {
    presence.bytes().first().is_some_and(|&byte| byte != 0)
}
