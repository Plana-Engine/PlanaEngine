use plana_core::bits::{BitReader, BitWriter, Packed};
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::reflect::{FieldFilter, FieldKind, FieldValue, kind_schema};
use plana_core::uuid::Uuid;

/// A place in the world's list of entities; the generation tells its present occupant from former ones.
/// The default one names no entity.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, PartialOrd, Ord, Hash)]
pub struct EntityId {
    pub index: u32,
    pub generation: u32,
}

impl EntityId {
    pub fn is_valid(self) -> bool {
        self.generation != 0
    }
    /// For code that does not know entities, such as the renderer.
    pub fn to_bits(self) -> u64 {
        u64::from(self.generation) << 32 | u64::from(self.index)
    }
    pub fn from_bits(bits: u64) -> Self {
        Self {
            index: bits as u32,
            generation: (bits >> 32) as u32,
        }
    }
}

/// A link to an entity: saved as the entity's UUID, resolved to its id when a system needs it.
#[derive(Clone, Copy, Debug, Default)]
pub struct EntityRef {
    pub id: Uuid,
    pub entity: EntityId,
}

impl EntityRef {
    pub fn to(id: Uuid) -> Self {
        Self {
            id,
            entity: EntityId::default(),
        }
    }
    pub fn is_set(&self) -> bool {
        self.id.is_valid()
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
    fn to_json(&self, _: FieldFilter) -> Json {
        Json::from(self.id.to_string())
    }
    fn from_json(value: &Json, _: FieldFilter) -> Result<Self> {
        plana_core::reflect::read_uuid(value).map(Self::to)
    }
    fn schema() -> Json {
        kind_schema(FieldKind::EntityRef, FieldKind::Int32)
    }
}
