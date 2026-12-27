//! Reads the names, JSON parts and numbers inside cooked files.

use plana_core::error::{Result, ResultContext};
use plana_core::json::Json;
use plana_core::reader::JsonObjectReader;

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
    let mut reader = JsonObjectReader::new(&root, "");
    let mut list = Vec::new();
    reader.read(what, &mut list);
    reader.finish()?;
    Ok(list)
}

pub(crate) fn read_metadata(
    bytes: &[u8],
    read_fields: impl FnOnce(&mut JsonObjectReader),
) -> Result<()> {
    let root = Json::parse(bytes).context("metadata")?;
    let mut reader = JsonObjectReader::new(&root, "metadata");
    read_fields(&mut reader);
    reader.finish()
}
