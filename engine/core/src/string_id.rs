use std::fmt;
use std::sync::atomic::{AtomicUsize, Ordering};
use std::sync::{LazyLock, PoisonError, RwLock};

use rustc_hash::FxHashMap;

use crate::hash::hash_string64;

/// A name held as a number made from its hash: cheap to compare and copy. Its text is kept for as long as the program
/// runs.
#[derive(Clone, Copy, Default, PartialEq, Eq, PartialOrd, Ord, Hash)]
pub struct StringId(u64);

static TEXTS: LazyLock<RwLock<FxHashMap<u64, &'static str>>> = LazyLock::new(RwLock::default);

/// Another machine can invent new names without end, and each is kept.
const MOST_BYTES_FROM_NETWORK: usize = 16 << 20;
static BYTES_FROM_NETWORK: AtomicUsize = AtomicUsize::new(0);

/// The id of a text, or the free one that it would get.
fn find(texts: &FxHashMap<u64, &'static str>, text: &str) -> Result<u64, u64> {
    let mut id = hash_string64(text).max(1);
    // Someone who wants to can find two texts with the same hash.
    while let Some(&kept) = texts.get(&id) {
        if kept == text {
            return Ok(id);
        }
        id = id.wrapping_add(1).max(1);
    }
    Err(id)
}

impl StringId {
    pub fn new(text: &str) -> Self {
        if text.is_empty() {
            return Self::default();
        }
        if let Some(known) = Self::known(text) {
            return known;
        }
        let mut texts = TEXTS.write().unwrap_or_else(PoisonError::into_inner);
        Self(find(&texts, text).unwrap_or_else(|free| {
            texts.insert(free, Box::leak(text.into()));
            free
        }))
    }

    fn known(text: &str) -> Option<Self> {
        let texts = TEXTS.read().unwrap_or_else(PoisonError::into_inner);
        find(&texts, text).ok().map(Self)
    }

    /// `None` once other machines have sent more new names than any game has.
    pub(crate) fn from_network(text: &str) -> Option<Self> {
        if !text.is_empty() && Self::known(text).is_none() {
            let before = BYTES_FROM_NETWORK.fetch_add(text.len(), Ordering::Relaxed);
            if before > MOST_BYTES_FROM_NETWORK {
                return None;
            }
        }
        Some(Self::new(text))
    }

    /// `None` for an empty text.
    pub fn named(text: &str) -> Option<Self> {
        (!text.is_empty()).then(|| Self::new(text))
    }

    pub fn value(self) -> u64 {
        self.0
    }

    pub fn is_empty(self) -> bool {
        self.0 == 0
    }

    pub fn text(self) -> &'static str {
        TEXTS
            .read()
            .unwrap_or_else(PoisonError::into_inner)
            .get(&self.0)
            .copied()
            .unwrap_or_default()
    }
}

impl fmt::Debug for StringId {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "{:?}", self.text())
    }
}
impl fmt::Display for StringId {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(self.text())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn two_texts_with_the_same_hash_are_two_names() {
        let (first, second) = (
            StringId::new("8yn0iYCKYHlIj4-BwPqk"),
            StringId::new("GReLUrM4wMqfg9yzV3KQ"),
        );
        assert_eq!(hash_string64(first.text()), hash_string64(second.text()));
        assert_ne!(first, second);
        assert_eq!(
            [first.text(), second.text()],
            ["8yn0iYCKYHlIj4-BwPqk", "GReLUrM4wMqfg9yzV3KQ"]
        );
        assert_eq!(StringId::new("GReLUrM4wMqfg9yzV3KQ"), second);
    }
}
