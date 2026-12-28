//! Reads the names, JSON parts and numbers inside cooked files.

use plana_core::error::{Result, ResultContext};
use plana_core::json::Json;
use plana_core::reader::{JsonObjectReader, read_object};

pub(crate) fn all_finite(values: &[f32]) -> bool {
    values.iter().all(|value| value.is_finite())
}

/// Empty when the name lies past the end of the names.
pub(crate) fn name_at(names: &[u8], offset: u32, length: u32) -> String {
    let begin = offset as usize;
    let name = names
        .get(begin..begin.saturating_add(length as usize))
        .unwrap_or_default();
    String::from_utf8_lossy(name).into_owned()
}

pub(crate) fn read_string_list(bytes: &[u8], what: &str) -> Result<Vec<String>> {
    let mut root = Json::object();
    root.set(what, Json::parse(bytes).context(what)?);
    read_object(&root, "", |root| root.get_or_default(what))
}

pub(crate) fn read_metadata<T>(
    bytes: &[u8],
    read_fields: impl FnOnce(&JsonObjectReader) -> Result<T>,
) -> Result<T> {
    let root = Json::parse(bytes).context("metadata")?;
    read_object(&root, "metadata", read_fields)
}
