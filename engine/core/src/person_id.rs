use std::fmt;

use crate::error::Result;
use crate::json::Json;
use crate::reflect::{FieldFilter, FieldKind, FieldValue, read_uuid};
use crate::uuid::Uuid;

/// Someone who plays, not one of the entities a `Uuid` usually names: the same on every machine and in every save.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, PartialOrd, Ord, Hash)]
pub struct PersonId(pub Uuid);

impl PersonId {
    pub fn parse(text: &str) -> Option<Self> {
        Uuid::parse(text).filter(|uuid| uuid.is_valid()).map(Self)
    }
    pub fn is_valid(self) -> bool {
        self.0.is_valid()
    }
}

impl fmt::Display for PersonId {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        self.0.fmt(f)
    }
}

impl FieldValue for PersonId {
    const KIND: FieldKind = FieldKind::String;
    fn to_json(&self, _: FieldFilter) -> Json {
        Json::from(self.0.to_string())
    }
    fn from_json(value: &Json, _: FieldFilter) -> Result<Self> {
        read_uuid(value).map(Self)
    }
}
