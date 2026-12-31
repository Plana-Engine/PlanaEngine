//! Hashes that are the same on every machine and in every version, so files may hold them.

/// FNV-1a, of bytes that come one part after the other.
#[derive(Clone, Copy, Debug)]
pub struct Hasher64(u64);

impl Default for Hasher64 {
    fn default() -> Self {
        Self(14_695_981_039_346_656_037)
    }
}

impl Hasher64 {
    pub fn add(&mut self, bytes: &[u8]) {
        self.0 = bytes.iter().fold(self.0, |hash, &byte| {
            (hash ^ u64::from(byte)).wrapping_mul(1_099_511_628_211)
        });
    }
    pub fn finish(self) -> u64 {
        self.0
    }
}

/// FNV-1a.
pub fn hash_bytes64(bytes: &[u8]) -> u64 {
    let mut hasher = Hasher64::default();
    hasher.add(bytes);
    hasher.finish()
}

pub fn hash_string64(text: &str) -> u64 {
    hash_bytes64(text.as_bytes())
}

/// Every bit of the value changes about half of the bits of the result (the last step of SplitMix64).
pub fn mix_bits(value: u64) -> u64 {
    let value = (value ^ (value >> 30)).wrapping_mul(0xBF58_476D_1CE4_E5B9);
    let value = (value ^ (value >> 27)).wrapping_mul(0x94D0_49BB_1331_11EB);
    value ^ (value >> 31)
}
