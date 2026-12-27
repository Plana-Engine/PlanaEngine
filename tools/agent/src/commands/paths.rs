//! The files that commands may write.

use plana_core::error::Result;
use plana_runtime::runtime::Runtime;

use crate::world_editor::refused;

pub(super) fn check_can_write(runtime: &Runtime, path: &str) -> Result<()> {
    if runtime.files().resolve_mounted_write_path(path).is_some() {
        return Ok(());
    }
    Err(refused(format!(
        "'{path}' is not inside a writable VFS mount; pass a logical path such as 'capture/<name>.png' or \
         'game://scenes/<name>.scene.json' (absolute and '..' paths are rejected)"
    )))
}
