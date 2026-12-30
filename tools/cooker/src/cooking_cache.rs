//! Keeps what is slow to make, compressed textures and the collision of meshes, so that the next cooking only makes what
//! changed.

use std::fs;
use std::path::PathBuf;
use std::sync::LazyLock;
use std::time::SystemTime;

use plana_core::error::Result;
use plana_core::uuid::Uuid;
use plana_platform::disk::{read_file, write_file_atomic};
use plana_platform::file_system::user_data_folder;

use crate::files::mark_as_needed_now;
use crate::format::content_hash;

/// The engine and its largest game take 1.6 GB.
const MOST_BYTES: u64 = 4 << 30;

/// A folder of results, each named after everything that went into it.
pub struct CookingCache {
    folder: PathBuf,
}

impl CookingCache {
    pub fn new(folder: PathBuf) -> Self {
        Self { folder }
    }

    /// The one that all checkouts of this person share. `None` for a person without a folder for data.
    pub fn of_this_person() -> Option<&'static Self> {
        static CACHE: LazyLock<Option<CookingCache>> = LazyLock::new(|| {
            // The name is from when it held only those.
            let folder = user_data_folder("plana")?.join("compressed_textures");
            Some(CookingCache::new(folder))
        });
        CACHE.as_ref()
    }

    fn file_of(&self, input: Uuid) -> PathBuf {
        self.folder.join(input.to_string())
    }

    /// A damaged file counts as none.
    pub fn find(&self, input: Uuid) -> Option<Vec<u8>> {
        let file = self.file_of(input);
        let mut bytes = read_file(&file).ok()?;
        let hash = bytes.split_off(bytes.len().checked_sub(size_of::<[u64; 2]>())?);
        if hash != hash_bytes_of(&bytes) {
            return None;
        }
        mark_as_needed_now(&file);
        Some(bytes)
    }

    pub fn keep(&self, input: Uuid, result: &[u8]) -> Result<()> {
        let bytes = [result, &hash_bytes_of(result)].concat();
        write_file_atomic(&self.file_of(input), &bytes)
    }

    /// Removes the results that were not needed for the longest time, once there are too many.
    pub fn remove_oldest(&self) {
        self.remove_oldest_beyond(MOST_BYTES);
    }

    pub fn remove_oldest_beyond(&self, most_bytes: u64) {
        let entries = fs::read_dir(&self.folder).into_iter().flatten().flatten();
        let mut files: Vec<(SystemTime, u64, PathBuf)> = entries
            .filter_map(|entry| {
                let metadata = entry.metadata().ok()?;
                Some((metadata.modified().ok()?, metadata.len(), entry.path()))
            })
            .collect();
        files.sort_unstable_by(|a, b| b.cmp(a));
        let mut kept_bytes = 0;
        for (_, size_bytes, file) in files {
            kept_bytes += size_bytes;
            if kept_bytes > most_bytes {
                // Another cooker may have removed it already.
                _ = fs::remove_file(file);
            }
        }
    }
}

/// What `Cargo.lock` says about a crate, which changes with its version.
pub fn locked_version(name: &str) -> &'static str {
    let mut packages = include_str!("../../../Cargo.lock").split("[[package]]");
    let line = format!("name = \"{name}\"\n");
    let package = packages.find(|package| package.contains(&line));
    package.expect("the cooker uses the crate")
}

fn hash_bytes_of(bytes: &[u8]) -> [u8; 16] {
    let hash = content_hash(bytes);
    bytemuck::cast([hash.high, hash.low])
}
