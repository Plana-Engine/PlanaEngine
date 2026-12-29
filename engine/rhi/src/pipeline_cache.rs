//! Keeps the driver's finished pipelines in a file, so that only the first start has to make them.

use std::path::PathBuf;
use std::sync::atomic::{AtomicBool, AtomicUsize, Ordering};

use plana_platform::disk::write_file_atomic;
use sha2::{Digest, Sha256};
use wgpu::Features;

use crate::vulkan;

const HASH_BYTES: usize = 32;
/// The driver never forgets a pipeline, so pipelines of older shaders pile up. A file above this starts anew.
const MOST_BYTES: usize = 64 << 20;

pub struct PipelineCacheFile {
    pub cache: wgpu::PipelineCache,
    file: PathBuf,
    /// Pipelines were made since the last `save`, or found in the cache.
    pub was_used: AtomicBool,
    /// Bytes of the cache as it is in the file. It only ever grows.
    saved_bytes: AtomicUsize,
}

/// The data after its hash. Empty when the file is missing or damaged, which some drivers do not survive.
fn whole_data(file: &[u8]) -> &[u8] {
    match file.split_at_checked(HASH_BYTES) {
        Some((hash, data)) if Sha256::digest(data).as_slice() == hash => data,
        _ => &[],
    }
}

impl PipelineCacheFile {
    /// `None` on graphics cards that cannot give their pipelines back.
    pub fn open(device: &wgpu::Device, file: PathBuf) -> Option<Self> {
        if !device.features().contains(Features::PIPELINE_CACHE) {
            return None;
        }
        let saved = std::fs::read(&file).unwrap_or_default();
        let data = if saved.len() > MOST_BYTES {
            &[]
        } else {
            whole_data(&saved)
        };
        Some(Self {
            cache: vulkan::create_pipeline_cache(device, data),
            file,
            was_used: AtomicBool::new(false),
            saved_bytes: AtomicUsize::new(data.len()),
        })
    }

    pub fn save(&self) {
        if !self.was_used.swap(false, Ordering::Relaxed) {
            return;
        }
        let Some(data) = self.cache.get_data() else {
            return;
        };
        if self.saved_bytes.swap(data.len(), Ordering::Relaxed) == data.len() {
            return;
        }
        let mut bytes = Sha256::digest(&data).to_vec();
        bytes.extend(data);
        if let Err(error) = write_file_atomic(&self.file, &bytes) {
            log::warn!(
                "The next start makes the pipelines of the graphics card again: {}",
                error.message
            );
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_damaged_file_counts_as_none() {
        let mut file = Sha256::digest(b"pipelines").to_vec();
        file.extend(b"pipelines");
        assert_eq!(whole_data(&file), b"pipelines");
        file.pop();
        assert_eq!(whole_data(&file), b"");
        assert_eq!(whole_data(b"short"), b"");
    }
}
