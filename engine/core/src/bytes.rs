//! Plain values out of file bytes, which may be cut short, and bytes as text.

use std::fmt::Write;

use bytemuck::AnyBitPattern;

/// The value whose bytes start at `offset`; `None` when they go past the end.
pub fn read_pod<T: AnyBitPattern>(bytes: &[u8], offset: usize) -> Option<T> {
    let end = offset.checked_add(size_of::<T>())?;
    bytes.get(offset..end).map(bytemuck::pod_read_unaligned)
}

/// Two lowercase digits for each byte.
pub fn to_hex(bytes: &[u8]) -> String {
    bytes.iter().fold(String::new(), |mut text, byte| {
        _ = write!(text, "{byte:02x}");
        text
    })
}
