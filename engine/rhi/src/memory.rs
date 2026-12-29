//! What the memory of the graphics card is used for.

use std::collections::HashMap;

use crate::Gpu;

const TEXTURES_OF_CONTENT: &str = "content textures";
const SMALL_PARTS: &str = "everything smaller";
const LEAST_PART_BYTES: u64 = 1 << 20;

/// All buffers and textures of one name.
#[derive(Clone, Debug, PartialEq)]
pub struct MemoryPart {
    pub name: String,
    pub bytes: u64,
}

#[derive(Clone, Debug, PartialEq)]
pub struct GpuMemory {
    pub used_bytes: u64,
    /// Taken from the driver, with what no buffer or texture uses now.
    pub reserved_bytes: u64,
    /// Together the used memory. The largest first, then what is too small to be listed.
    pub parts: Vec<MemoryPart>,
}

impl Gpu {
    /// Quick to ask in every frame.
    pub fn used_memory_bytes(&self) -> u64 {
        let counters = self.device.get_internal_counters().hal;
        let used = [
            counters.buffer_memory,
            counters.texture_memory,
            counters.acceleration_structure_memory,
        ];
        used.iter().map(|bytes| bytes.read().max(0) as u64).sum()
    }

    /// `None` where the driver manages it.
    pub fn memory(&self) -> Option<GpuMemory> {
        let report = self.device.generate_allocator_report()?;
        let allocations = report.allocations.iter();
        Some(GpuMemory {
            used_bytes: report.total_allocated_bytes,
            reserved_bytes: report.total_reserved_bytes,
            parts: parts_of(allocations.map(|part| (part.name.as_str(), part.size))),
        })
    }
}

fn parts_of<'a>(allocations: impl Iterator<Item = (&'a str, u64)>) -> Vec<MemoryPart> {
    let mut bytes_by_name = HashMap::<&str, u64>::new();
    for (name, bytes) in allocations {
        // Only what comes from a file is named by a path.
        let name = if name.contains("://") {
            TEXTURES_OF_CONTENT
        } else {
            name
        };
        *bytes_by_name.entry(name).or_default() += bytes;
    }
    let part = |(name, bytes): (&str, u64)| MemoryPart {
        name: name.to_owned(),
        bytes,
    };
    let (mut parts, small): (Vec<_>, Vec<_>) = bytes_by_name
        .into_iter()
        .map(part)
        .partition(|part| part.bytes >= LEAST_PART_BYTES);
    parts.sort_by(|left, right| (right.bytes, &left.name).cmp(&(left.bytes, &right.name)));
    if !small.is_empty() {
        let bytes = small.iter().map(|part| part.bytes).sum();
        parts.push(part((SMALL_PARTS, bytes)));
    }
    parts
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn memory_is_added_up_by_name_with_the_textures_of_content_as_one() {
        const MB: u64 = 1 << 20;
        let allocations = [
            ("depth", 2 * MB),
            ("bloom", MB),
            ("engine://a.png", MB),
            ("bloom", 2 * MB),
            ("game://b.glb/c", 4 * MB),
            ("globals", 100),
            ("lights", 20),
        ];
        let parts = parts_of(allocations.into_iter());
        let told: Vec<_> = parts.iter().map(|p| (p.name.as_str(), p.bytes)).collect();
        let expected = [
            (TEXTURES_OF_CONTENT, 5 * MB),
            ("bloom", 3 * MB),
            ("depth", 2 * MB),
            (SMALL_PARTS, 120),
        ];
        assert_eq!(told, expected);
    }
}
