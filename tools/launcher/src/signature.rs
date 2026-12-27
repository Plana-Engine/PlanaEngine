//! The proof that a release is ours.

use base64::Engine as _;
use base64::prelude::BASE64_STANDARD;
use p256::ecdsa::signature::Verifier as _;
use p256::ecdsa::{Signature, VerifyingKey};

/// What `scripts/release/make_release_key.ps1` wrote. Nobody but the release workflow has its other half.
pub const RELEASE_PUBLIC_KEY: &str = include_str!("../release_public_key.txt");

/// `public_key` is a Windows `BCRYPT_ECCPUBLIC_BLOB`: "ECS1", the size of a coordinate, X and Y. `signature` is the
/// ECDSA P-256 signature of the text's SHA-256 hash: r and s. Both in base64.
pub fn is_signature_valid(text: &str, signature: &str, public_key: &str) -> bool {
    let key = decode(public_key).and_then(|blob| {
        let point = blob.strip_prefix(b"ECS1\x20\0\0\0")?;
        VerifyingKey::from_sec1_bytes(&[&[4], point].concat()).ok()
    });
    let signature = decode(signature).and_then(|bytes| Signature::from_slice(&bytes).ok());
    match (key, signature) {
        (Some(key), Some(signature)) => key.verify(text.as_bytes(), &signature).is_ok(),
        _ => false,
    }
}

fn decode(base64: &str) -> Option<Vec<u8>> {
    BASE64_STANDARD.decode(base64.trim_ascii()).ok()
}
