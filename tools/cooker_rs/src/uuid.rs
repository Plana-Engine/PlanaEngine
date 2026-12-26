use std::hash::{BuildHasher, RandomState};
use std::fmt;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, PartialOrd, Ord)]
pub struct Uuid {
    pub high: u64,
    pub low: u64,
}

pub fn hash_string64(text: &str) -> u64 {
    text.bytes().fold(14_695_981_039_346_656_037, |hash, byte| (hash ^ u64::from(byte)).wrapping_mul(1_099_511_628_211))
}

fn split_mix64(state: u64) -> u64 {
    let mut z = state.wrapping_add(0x9E37_79B9_7F4A_7C15);
    z = (z ^ (z >> 30)).wrapping_mul(0xBF58_476D_1CE4_E5B9);
    z = (z ^ (z >> 27)).wrapping_mul(0x94D0_49BB_1331_11EB);
    z ^ (z >> 31)
}

impl Uuid {
    /// An RFC 9562 version 5 UUID made from a name.
    pub fn new_random() -> Self {
        // The standard library seeds each RandomState from the system's random numbers.
        let word = || RandomState::new().hash_one(0);
        Self { high: word(), low: word() }
    }

    pub fn from_name(name: &str) -> Self {
        let high = hash_string64(name);
        let low = name.bytes().fold(0xCBF2_9CE4_8422_2325 ^ name.len() as u64, |low, byte| {
            split_mix64(low ^ u64::from(byte).wrapping_add(0x9E37_79B9_7F4A_7C15))
        });
        Self {
            high: (high & 0xFFFF_FFFF_FFFF_0FFF) | (5 << 12),
            low: (low & 0x3FFF_FFFF_FFFF_FFFF) | 0x8000_0000_0000_0000,
        }
    }
}

impl fmt::Display for Uuid {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(
            f,
            "{:08x}-{:04x}-{:04x}-{:04x}-{:012x}",
            self.high >> 32,
            (self.high >> 16) & 0xFFFF,
            self.high & 0xFFFF,
            self.low >> 48,
            self.low & 0xFFFF_FFFF_FFFF
        )
    }
}
