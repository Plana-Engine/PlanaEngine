use std::num::NonZeroU32;

use plana_core::bits::{BitReader, BitWriter, Packed};
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::reflect::{FieldFilter, FieldKind, FieldValue, kind_schema};
use plana_core::uuid::{NIL_TEXT, Uuid};

/// A place in the world's list of entities; the generation tells its present occupant from former ones.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord, Hash)]
pub struct EntityId {
    pub index: u32,
    pub generation: NonZeroU32,
}

impl EntityId {
    /// For code that does not know entities, such as the renderer.
    pub fn to_bits(self) -> u64 {
        u64::from(self.generation.get()) << 32 | u64::from(self.index)
    }
    /// `None` for bits that `to_bits` never gives, such as 0.
    pub fn from_bits(bits: u64) -> Option<Self> {
        Some(Self {
            index: bits as u32,
            generation: NonZeroU32::new((bits >> 32) as u32)?,
        })
    }
}

/// A link to an entity: saved as the entity's UUID, resolved to its id when a system needs it. A field that may name none
/// is an `Option`, which files write as the nil UUID. In a field that needs one the default is one that nobody filled in
/// yet: it resolves to nothing, like a link to an entity that is gone.
#[derive(Clone, Copy, Debug)]
pub struct EntityRef {
    pub id: Uuid,
    /// Where the entity was when the link was made.
    pub entity: Option<EntityId>,
}

impl EntityRef {
    pub fn to(id: Uuid) -> Self {
        Self { id, entity: None }
    }
}

impl Default for EntityRef {
    fn default() -> Self {
        Self::to(Uuid::NIL)
    }
}

impl PartialEq for EntityRef {
    fn eq(&self, other: &Self) -> bool {
        self.id == other.id
    }
}

impl Packed for EntityRef {
    fn pack(&self, writer: &mut BitWriter, precision: f64) {
        self.id.pack(writer, precision);
    }
    fn unpack(reader: &mut BitReader, precision: f64) -> Option<Self> {
        Uuid::unpack(reader, precision).map(Self::to)
    }
}

impl FieldValue for EntityRef {
    const KIND: FieldKind = FieldKind::EntityRef;
    const NONE_TEXT: Option<&str> = Some(NIL_TEXT);
    fn to_json(&self, _: FieldFilter) -> Json {
        Json::from(self.id.to_string())
    }
    fn from_json(value: &Json, _: FieldFilter) -> Result<Self> {
        if value.as_str() == Some(NIL_TEXT) {
            return Ok(Self::default());
        }
        plana_core::reflect::read_uuid(value).map(Self::to)
    }
    fn schema() -> Json {
        kind_schema(FieldKind::EntityRef, FieldKind::I32)
    }
}
