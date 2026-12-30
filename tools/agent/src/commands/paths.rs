//! The files that commands may read and write.

use std::path::{Path, PathBuf};

use plana_core::error::{Error, Result};
use plana_runtime::runtime::Runtime;

pub(crate) fn find_readable_file(runtime: &Runtime, path: &str) -> Result<PathBuf> {
    runtime
        .files()
        .find_mounted_loose_file(path)
        .ok_or_else(|| {
            Error::not_found(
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
            Error::refused(format!(
                "'{path}' is not inside a writable VFS mount; pass a logical path such as 'capture/<name>.png' or \
                 'game://scenes/<name>.scene.json' (absolute and '..' paths are rejected)"
            ))
        })
}

pub(crate) fn find_writable_capture_png(runtime: &Runtime, path: &str) -> Result<PathBuf> {
    find_writable_capture(runtime, path, "png")
}

pub(super) fn find_writable_capture(
    runtime: &Runtime,
    path: &str,
    ending: &str,
) -> Result<PathBuf> {
    let is_in_captures = path.starts_with("capture/") || path.starts_with("capture://");
    let has_ending = Path::new(path)
        .extension()
        .is_some_and(|extension| extension.eq_ignore_ascii_case(ending));
    if !is_in_captures || !has_ending {
        return Err(Error::refused(format!(
            "'{path}' is not a .{ending} file in the capture folder; pass a path such as 'capture/<name>.{ending}'"
        )));
    }
    find_writable_file(runtime, path)
}
