//! The kind of a packet or message, which is its first byte.

use plana_core::bits::{BitReader, BitWriter};
use plana_core::reflect::NamedEnum;

const BITS: u32 = 8;

pub fn write_kind<T: NamedEnum>(writer: &mut BitWriter, kind: T) {
    let index = T::ALL.iter().position(|&(_, known)| known == kind);
    writer.write_bits(index.unwrap_or_default() as u64, BITS);
}

pub fn begin<T: NamedEnum>(kind: T) -> BitWriter {
    let mut writer = BitWriter::default();
    write_kind(&mut writer, kind);
    writer
}

pub fn read_kind<T: NamedEnum>(reader: &mut BitReader) -> Option<T> {
    let index = reader.read_bits(BITS)?;
    match T::ALL.get(index as usize) {
        Some(&(_, kind)) => Some(kind),
        None => reader.fail(),
    }
}
