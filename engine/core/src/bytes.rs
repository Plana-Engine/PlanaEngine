//! Reads plain values out of file bytes, which may be cut short.

use bytemuck::AnyBitPattern;

/// The value whose bytes start at `offset`; `None` when they go past the end.
pub fn read_pod<T: AnyBitPattern>(bytes: &[u8], offset: usize) -> Option<T> {
    let end = offset.checked_add(size_of::<T>())?;
    bytes.get(offset..end).map(bytemuck::pod_read_unaligned)
}
