//! Hashes that are the same on every machine and in every version, so files may hold them.

/// FNV-1a.
pub fn hash_bytes64(bytes: &[u8]) -> u64 {
    bytes
        .iter()
        .fold(14_695_981_039_346_656_037, |hash, &byte| {
            (hash ^ u64::from(byte)).wrapping_mul(1_099_511_628_211)
        })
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
