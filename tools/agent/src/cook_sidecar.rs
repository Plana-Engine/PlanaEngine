//! The `.cook.json` beside a model, which says how it is cooked.

use plana_asset::source_files::SIDECAR_SUFFIX;
use plana_core::bail;
use plana_core::error::Result;
use plana_core::json::Json;
use plana_platform::file_system::FileSystem;
use plana_platform::files::Files as _;

pub fn sidecar_path(model_file: &str) -> String {
    format!("{model_file}{SIDECAR_SUFFIX}")
}

/// An empty object for a file that is not there yet.
pub fn read_object_file(files: &FileSystem, path: &str) -> Result<Json> {
    if !files.exists(path) {
        return Ok(Json::object());
    }
    let document = files.read_json(path)?;
    if !document.is_object() {
        bail!("'{path}' is not a JSON object");
    }
    Ok(document)
}
