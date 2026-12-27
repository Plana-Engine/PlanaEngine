use std::cell::Cell;
use std::fmt;
use std::hash::{BuildHasher, RandomState};

thread_local! {
    static REPEATED: Cell<Option<u64>> = const { Cell::new(None) };
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, PartialOrd, Ord, Hash)]
pub struct Uuid {
    pub high: u64,
    pub low: u64,
}

pub fn hash_string64(text: &str) -> u64 {
    hash_bytes64(text.as_bytes())
}

/// The same for the same bytes on every machine, so files may hold it.
pub fn hash_bytes64(bytes: &[u8]) -> u64 {
    bytes
        .iter()
        .fold(14_695_981_039_346_656_037, |hash, &byte| {
            (hash ^ u64::from(byte)).wrapping_mul(1_099_511_628_211)
        })
}

fn split_mix64(state: u64) -> u64 {
    let mut z = state.wrapping_add(0x9E37_79B9_7F4A_7C15);
    z = (z ^ (z >> 30)).wrapping_mul(0xBF58_476D_1CE4_E5B9);
    z = (z ^ (z >> 27)).wrapping_mul(0x94D0_49BB_1331_11EB);
    z ^ (z >> 31)
}

impl Uuid {
    pub fn is_valid(self) -> bool {
        self != Self::default()
    }

    /// Marks the 128 bits as an RFC 9562 UUID: version 4 is random, version 5 comes from a name.
    fn with_version(version: u64, high: u64, low: u64) -> Self {
        Self {
            high: (high & 0xFFFF_FFFF_FFFF_0FFF) | (version << 12),
            low: (low & 0x3FFF_FFFF_FFFF_FFFF) | 0x8000_0000_0000_0000,
        }
    }

    pub fn from_seed(seed: u64, counter: u64) -> Self {
        const ROUND_KEYS: [u64; 4] = [
            0x9E37_79B9_7F4A_7C15,
            0xD6E8_FEB8_6659_FD93,
            0xA076_1D64_78BD_642F,
            0xE703_7ED1_A0B4_28DB,
        ];
        let (left, right) = ROUND_KEYS
            .iter()
            .fold((seed, counter), |(left, right), round_key| {
                (right, left ^ split_mix64(right ^ round_key))
            });
        Self::with_version(4, left, right)
    }

    /// For tests and comparisons: from here on `new_random` gives this thread the same ones in every run.
    pub fn repeat_random() {
        REPEATED.set(Some(0));
    }

    pub fn new_random() -> Self {
        if let Some(count) = REPEATED.get() {
            REPEATED.set(Some(count + 1));
            return Self::from_seed(0x5EED, count);
        }
        // The standard library seeds each RandomState from the system's random numbers.
        let word = || RandomState::new().hash_one(0);
        Self::with_version(4, word(), word())
    }

    /// 32 hex digits, or the same with dashes as 8-4-4-4-12.
    pub fn parse(text: &str) -> Option<Self> {
        const DASHES: [usize; 4] = [8, 13, 18, 23];
        let bytes = text.as_bytes();
        let digits = match bytes.len() {
            32 => bytes.to_vec(),
            36 if DASHES.iter().all(|&place| bytes[place] == b'-') => bytes
                .iter()
                .enumerate()
                .filter(|(place, _)| !DASHES.contains(place))
                .map(|(_, byte)| *byte)
                .collect(),
            _ => return None,
        };
        let value = digits.iter().try_fold(0_u128, |value, &digit| {
            Some((value << 4) | u128::from(char::from(digit).to_digit(16)?))
        })?;
        Some(Self {
            high: (value >> 64) as u64,
            low: value as u64,
        })
    }

    /// The same UUID for the same name.
    pub fn from_name(name: &str) -> Self {
        let high = hash_string64(name);
        let low = name
            .bytes()
            .fold(0xCBF2_9CE4_8422_2325 ^ name.len() as u64, |low, byte| {
                split_mix64(low ^ u64::from(byte).wrapping_add(0x9E37_79B9_7F4A_7C15))
            });
        Self::with_version(5, high, low)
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
