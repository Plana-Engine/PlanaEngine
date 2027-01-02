//! A snapshot lasts one poll. Missing or incomplete information always asks for a content check.

#[cfg(not(windows))]
use std::path::Path;

#[cfg(windows)]
mod windows;
#[cfg(windows)]
pub(super) use windows::{Version, read};

#[cfg(not(windows))]
#[derive(Clone, Copy, PartialEq)]
pub(super) struct Version {
    device: u64,
    inode: u64,
    changed: (i64, i64),
    written: (i64, i64),
    size: u64,
}

#[cfg(not(windows))]
pub(super) fn read<'a>(paths: impl ExactSizeIterator<Item = &'a Path>) -> Vec<Option<Version>> {
    paths.map(version).collect()
}

#[cfg(unix)]
fn version(path: &Path) -> Option<Version> {
    use std::os::unix::fs::MetadataExt as _;
    let info = path.metadata().ok()?;
    info.is_file().then(|| Version {
        device: info.dev(),
        inode: info.ino(),
        changed: (info.ctime(), info.ctime_nsec()),
        written: (info.mtime(), info.mtime_nsec()),
        size: info.size(),
    })
}

#[cfg(not(any(unix, windows)))]
fn version(_: &Path) -> Option<Version> {
    None
}
