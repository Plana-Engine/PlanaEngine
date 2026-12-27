//! The files that commands may read and write.

use std::path::{Path, PathBuf};

use plana_core::error::{Error, ErrorCode, Result};
use plana_runtime::runtime::Runtime;

use crate::world_editor::refused;

pub(crate) fn find_readable_file(runtime: &Runtime, path: &str) -> Result<PathBuf> {
    runtime
        .files()
        .find_mounted_loose_file(path)
        .ok_or_else(|| {
            Error::new(
                ErrorCode::NotFound,
                format!(
                    "'{path}' is not an existing file inside a VFS mount; pass a logical path such as \
                     'engine://scenes/<name>.scene.json' or 'game://scenes/<name>.scene.json' (absolute and '..' \
                     paths are rejected)"
                ),
            )
        })
}

pub(super) fn find_writable_file(runtime: &Runtime, path: &str) -> Result<PathBuf> {
    runtime
        .files()
        .resolve_mounted_write_path(path)
        .ok_or_else(|| {
            refused(format!(
                "'{path}' is not inside a writable VFS mount; pass a logical path such as 'capture/<name>.png' or \
                 'game://scenes/<name>.scene.json' (absolute and '..' paths are rejected)"
            ))
        })
}

pub(super) fn find_writable_capture_png(runtime: &Runtime, path: &str) -> Result<PathBuf> {
    let is_in_captures = path.starts_with("capture/") || path.starts_with("capture://");
    let is_png = Path::new(path)
        .extension()
        .is_some_and(|extension| extension.eq_ignore_ascii_case("png"));
    if !is_in_captures || !is_png {
        return Err(refused(format!(
            "'{path}' is not a PNG in the capture folder; pass a path such as 'capture/<name>.png'"
        )));
    }
    find_writable_file(runtime, path)
}
