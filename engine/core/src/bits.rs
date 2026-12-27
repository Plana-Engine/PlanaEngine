//! Values in few bits, as they travel between machines.

use crate::angle::{Degrees, Radians};
use crate::asset_path::{AssetPath, PathKind};
use crate::math::{DVec3, Quat, Vec2, Vec3, Vec4, WorldPosition};
use crate::reflect::NamedEnum;
use crate::string_id::StringId;
use crate::uuid::Uuid;

const GROUP_BITS: u32 = 4;

/// Bits that a value of 0 to `max_value` needs.
pub const fn bits_for(max_value: u64) -> u32 {
    max_value.bit_width()
}

fn low_bits(value: u64, count: u32) -> u64 {
    if count == 64 {
        value
    } else {
        value & ((1 << count) - 1)
    }
}

#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct BitWriter {
    bytes: Vec<u8>,
    bit_count: usize,
}

impl BitWriter {
    pub fn write_bits(&mut self, mut value: u64, count: u32) {
        assert!(
            low_bits(value, count) == value,
            "{value} needs more than {count} bits"
        );
        let mut left = count;
        while left > 0 {
            let used = (self.bit_count % 8) as u32;
            if used == 0 {
                self.bytes.push(0);
            }
            let taken = left.min(8 - used);
            if let Some(last) = self.bytes.last_mut() {
                *last |= (low_bits(value, taken) << used) as u8;
            }
            value = value.checked_shr(taken).unwrap_or(0);
            self.bit_count += taken as usize;
            left -= taken;
        }
    }
    pub fn write_bool(&mut self, value: bool) {
        self.write_bits(u64::from(value), 1);
    }
    /// Small numbers take few bits: 4 bits of value and one that says whether more follow.
    pub fn write_unsigned(&mut self, mut value: u64) {
        loop {
            self.write_bits(low_bits(value, GROUP_BITS), GROUP_BITS);
            value >>= GROUP_BITS;
            self.write_bool(value != 0);
            if value == 0 {
                return;
            }
        }
    }
    pub fn write_signed(&mut self, value: i64) {
        // The sign goes to the lowest bit, so a small negative number is short too.
        self.write_unsigned(((value << 1) ^ (value >> 63)) as u64);
    }
    pub fn write_bytes(&mut self, bytes: &[u8]) {
        self.append(bytes, bytes.len() * 8);
    }
    pub fn write_text(&mut self, text: &str) {
        self.write_unsigned(text.len() as u64);
        self.write_bytes(text.as_bytes());
    }
    /// The first `bit_count` bits of another writer's bytes.
    pub fn append(&mut self, bytes: &[u8], bit_count: usize) {
        let (whole, rest) = bytes.split_at(bit_count / 8);
        if self.bit_count.is_multiple_of(8) {
            self.bytes.extend_from_slice(whole);
            self.bit_count += whole.len() * 8;
        } else {
            whole
                .iter()
                .for_each(|&byte| self.write_bits(u64::from(byte), 8));
        }
        let left = (bit_count % 8) as u32;
        if left > 0 {
            self.write_bits(low_bits(u64::from(rest[0]), left), left);
        }
    }

    pub fn bit_count(&self) -> usize {
        self.bit_count
    }
    pub fn bytes(&self) -> &[u8] {
        &self.bytes
    }
    pub fn into_bytes(self) -> Vec<u8> {
        self.bytes
    }
    /// Starts anew in the same memory.
    pub fn clear(&mut self) {
        self.bytes.clear();
        self.bit_count = 0;
    }
}

/// Reads what a `BitWriter` wrote, from bytes that may be cut short or made up. After the first read that fails every
/// other one fails too.
#[derive(Clone, Debug)]
pub struct BitReader<'a> {
    bytes: &'a [u8],
    position: usize,
}

impl<'a> BitReader<'a> {
    pub fn new(bytes: &'a [u8]) -> Self {
        Self { bytes, position: 0 }
    }

    pub fn bits_left(&self) -> usize {
        self.bytes.len() * 8 - self.position
    }
    /// For a value that was read but makes no sense.
    pub fn fail<T>(&mut self) -> Option<T> {
        self.bytes = &[];
        self.position = 0;
        None
    }

    pub fn read_bits(&mut self, count: u32) -> Option<u64> {
        if self.bits_left() < count as usize {
            return self.fail();
        }
        let mut value = 0;
        let mut read = 0;
        while read < count {
            let used = (self.position % 8) as u32;
            let taken = (8 - used).min(count - read);
            let part = low_bits(u64::from(self.bytes[self.position / 8] >> used), taken);
            value |= part << read;
            read += taken;
            self.position += taken as usize;
        }
        Some(value)
    }
    pub fn read_bool(&mut self) -> Option<bool> {
        self.read_bits(1).map(|bit| bit != 0)
    }
    pub fn read_unsigned(&mut self) -> Option<u64> {
        let mut value = 0;
        for shift in (0..u64::BITS).step_by(GROUP_BITS as usize) {
            value |= self.read_bits(GROUP_BITS)? << shift;
            if !self.read_bool()? {
                return Some(value);
            }
        }
        self.fail()
    }
    /// Fails for a number above `max`.
    pub fn read_unsigned_to(&mut self, max: u64) -> Option<u64> {
        let value = self.read_unsigned()?;
        if value > max {
            self.fail()
        } else {
            Some(value)
        }
    }
    pub fn read_signed(&mut self) -> Option<i64> {
        let raw = self.read_unsigned()?;
        Some((raw >> 1) as i64 ^ -((raw & 1) as i64))
    }
    pub fn read_bytes(&mut self, count: usize) -> Option<Vec<u8>> {
        if self.bits_left() / 8 < count {
            return self.fail();
        }
        (0..count)
            .map(|_| self.read_bits(8).map(|byte| byte as u8))
            .collect()
    }
    pub fn read_text(&mut self, max_length: usize) -> Option<String> {
        let length = self.read_unsigned_to(max_length as u64)?;
        let bytes = self.read_bytes(length as usize)?;
        String::from_utf8(bytes).ok().or_else(|| self.fail())
    }
}

const MAX_TEXT_LENGTH: usize = 4096;
const MAX_LIST_LENGTH: u64 = 4096;

/// How a value travels. Numbers are rounded to a multiple of `precision`; 0 keeps every bit. `unpack` refuses what the
/// type cannot hold, such as an unknown enum value or a number that is not finite.
pub trait Packed: Sized {
    fn pack(&self, writer: &mut BitWriter, precision: f64);
    fn unpack(reader: &mut BitReader, precision: f64) -> Option<Self>;
}

impl Packed for bool {
    fn pack(&self, writer: &mut BitWriter, _: f64) {
        writer.write_bool(*self);
    }
    fn unpack(reader: &mut BitReader, _: f64) -> Option<Self> {
        reader.read_bool()
    }
}

macro_rules! integers {
    ($write:ident, $read:ident: $($type:ty)*) => { $(
        impl Packed for $type {
            fn pack(&self, writer: &mut BitWriter, _: f64) {
                writer.$write((*self).into());
            }
            fn unpack(reader: &mut BitReader, _: f64) -> Option<Self> {
                let number = reader.$read()?;
                Self::try_from(number).ok().or_else(|| reader.fail())
            }
        }
    )* };
}
integers!(write_unsigned, read_unsigned: u8 u16 u32 u64);
integers!(write_signed, read_signed: i8 i16 i32 i64);

const LARGEST_STEP_COUNT: f64 = 4.0e18;

macro_rules! floats {
    ($($type:ty, $bits:ty;)*) => { $(
        impl Packed for $type {
            fn pack(&self, writer: &mut BitWriter, precision: f64) {
                let finite = if self.is_finite() { *self } else { 0.0 };
                if precision > 0.0 {
                    let steps = (f64::from(finite) / precision).round();
                    writer.write_signed(steps.clamp(-LARGEST_STEP_COUNT, LARGEST_STEP_COUNT) as i64);
                } else {
                    writer.write_bits(finite.to_bits().into(), <$bits>::BITS);
                }
            }
            fn unpack(reader: &mut BitReader, precision: f64) -> Option<Self> {
                let number = if precision > 0.0 {
                    (reader.read_signed()? as f64 * precision) as Self
                } else {
                    Self::from_bits(reader.read_bits(<$bits>::BITS)? as $bits)
                };
                if number.is_finite() { Some(number) } else { reader.fail() }
            }
        }
    )* };
}
floats! {
    f32, u32;
    f64, u64;
}

macro_rules! numbers {
    ($($type:ident { $($part:tt)* })*) => { $(
        impl Packed for $type {
            fn pack(&self, writer: &mut BitWriter, precision: f64) {
                $(self.$part.pack(writer, precision);)*
            }
            fn unpack(reader: &mut BitReader, precision: f64) -> Option<Self> {
                Some(Self { $($part: Packed::unpack(reader, precision)?),* })
            }
        }
    )* };
}
numbers! {
    Degrees { 0 }
    Radians { 0 }
    Vec2 { x y }
    Vec3 { x y z }
    Vec4 { x y z w }
    DVec3 { x y z }
    WorldPosition { x y z }
}

/// The largest of the four parts follows from the other three, which stay within this on both sides.
const LARGEST_SMALL_PART: f64 = std::f64::consts::FRAC_1_SQRT_2;
const FINEST_ROTATION_PRECISION: f64 = 1.0e-6;

fn steps_to_edge(precision: f64) -> u64 {
    (LARGEST_SMALL_PART / precision.max(FINEST_ROTATION_PRECISION)).ceil() as u64
}

/// It comes back as a unit quaternion, maybe with the opposite sign, which turns the same way.
impl Packed for Quat {
    fn pack(&self, writer: &mut BitWriter, precision: f64) {
        let length = f64::from(self.dot(*self)).sqrt();
        let parts = if length.is_finite() && length > 1.0e-6 {
            [self.w, self.x, self.y, self.z].map(|part| f64::from(part) / length)
        } else {
            [1.0, 0.0, 0.0, 0.0]
        };
        let largest = (1..4).fold(0, |best, index| {
            if parts[index].abs() > parts[best].abs() {
                index
            } else {
                best
            }
        });
        let sign = if parts[largest] < 0.0 { -1.0 } else { 1.0 };
        let edge = steps_to_edge(precision);
        writer.write_bits(largest as u64, 2);
        for part in (0..4)
            .filter(|&index| index != largest)
            .map(|index| parts[index])
        {
            let steps = (sign * part / LARGEST_SMALL_PART * edge as f64).round();
            let from_lower_edge = (steps + edge as f64).max(0.0) as u64;
            writer.write_bits(from_lower_edge.min(2 * edge), bits_for(2 * edge));
        }
    }
    fn unpack(reader: &mut BitReader, precision: f64) -> Option<Self> {
        let edge = steps_to_edge(precision);
        let largest = reader.read_bits(2)? as usize;
        let mut parts = [0.0; 4];
        let mut rest = 1.0;
        for index in (0..4).filter(|&index| index != largest) {
            let from_lower_edge = reader.read_bits(bits_for(2 * edge))?;
            if from_lower_edge > 2 * edge {
                return reader.fail();
            }
            parts[index] =
                (from_lower_edge as f64 - edge as f64) / edge as f64 * LARGEST_SMALL_PART;
            rest -= parts[index] * parts[index];
        }
        parts[largest] = f64::max(rest, 0.0).sqrt();
        let [w, x, y, z] = parts.map(|part| part as f32);
        Some(Quat::from_xyzw(x, y, z, w).normalize())
    }
}

impl Packed for Uuid {
    fn pack(&self, writer: &mut BitWriter, _: f64) {
        writer.write_bool(self.is_valid());
        if self.is_valid() {
            writer.write_bits(self.high, 64);
            writer.write_bits(self.low, 64);
        }
    }
    fn unpack(reader: &mut BitReader, _: f64) -> Option<Self> {
        if !reader.read_bool()? {
            return Some(Self::default());
        }
        Some(Self {
            high: reader.read_bits(64)?,
            low: reader.read_bits(64)?,
        })
    }
}

impl Packed for String {
    fn pack(&self, writer: &mut BitWriter, _: f64) {
        writer.write_text(self);
    }
    fn unpack(reader: &mut BitReader, _: f64) -> Option<Self> {
        reader.read_text(MAX_TEXT_LENGTH)
    }
}

impl Packed for StringId {
    fn pack(&self, writer: &mut BitWriter, _: f64) {
        writer.write_text(self.text());
    }
    fn unpack(reader: &mut BitReader, _: f64) -> Option<Self> {
        reader
            .read_text(MAX_TEXT_LENGTH)
            .map(|text| Self::new(&text))
    }
}

impl<Kind: PathKind> Packed for AssetPath<Kind> {
    fn pack(&self, writer: &mut BitWriter, _: f64) {
        writer.write_text(self.as_str());
    }
    fn unpack(reader: &mut BitReader, _: f64) -> Option<Self> {
        reader.read_text(MAX_TEXT_LENGTH).map(Self::from_text)
    }
}

pub fn pack_enum<T: NamedEnum>(value: T, writer: &mut BitWriter) {
    let index = T::ALL
        .iter()
        .position(|&(_, known)| known == value)
        .unwrap_or(0);
    writer.write_bits(index as u64, bits_for(T::ALL.len() as u64 - 1));
}
pub fn unpack_enum<T: NamedEnum>(reader: &mut BitReader) -> Option<T> {
    let index = reader.read_bits(bits_for(T::ALL.len() as u64 - 1))?;
    T::ALL
        .get(index as usize)
        .map(|&(_, value)| value)
        .or_else(|| reader.fail())
}

impl<T: Packed> Packed for Option<T> {
    fn pack(&self, writer: &mut BitWriter, precision: f64) {
        writer.write_bool(self.is_some());
        if let Some(value) = self {
            value.pack(writer, precision);
        }
    }
    fn unpack(reader: &mut BitReader, precision: f64) -> Option<Self> {
        if reader.read_bool()? {
            T::unpack(reader, precision).map(Some)
        } else {
            Some(None)
        }
    }
}

impl<T: Packed> Packed for Vec<T> {
    fn pack(&self, writer: &mut BitWriter, precision: f64) {
        writer.write_unsigned(self.len() as u64);
        self.iter()
            .for_each(|element| element.pack(writer, precision));
    }
    fn unpack(reader: &mut BitReader, precision: f64) -> Option<Self> {
        let count = reader.read_unsigned_to(MAX_LIST_LENGTH)?;
        (0..count).map(|_| T::unpack(reader, precision)).collect()
    }
}
