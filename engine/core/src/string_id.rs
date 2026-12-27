use std::collections::HashMap;
use std::fmt;
use std::sync::{LazyLock, PoisonError, RwLock};

use crate::hash::hash_string64;

/// A name held as its hash: cheap to compare and copy. Its text is kept for as long as the program runs.
#[derive(Clone, Copy, Default, PartialEq, Eq, PartialOrd, Ord, Hash)]
pub struct StringId(u64);

static TEXTS: LazyLock<RwLock<HashMap<u64, &'static str>>> = LazyLock::new(RwLock::default);

impl StringId {
    pub const EMPTY: Self = Self(0);

    pub fn new(text: &str) -> Self {
        if text.is_empty() {
            return Self::default();
        }
        let hash = hash_string64(text);
        assert_ne!(hash, 0, "StringId: '{text}' hashes to the empty id");
        let known = TEXTS
            .read()
            .unwrap_or_else(PoisonError::into_inner)
            .get(&hash)
            .copied();
        let kept = known.unwrap_or_else(|| {
            let mut texts = TEXTS.write().unwrap_or_else(PoisonError::into_inner);
            texts.entry(hash).or_insert_with(|| Box::leak(text.into()))
        });
        assert_eq!(
            kept, text,
            "StringId: two texts have the same hash; rename one"
        );
        Self(hash)
    }

    /// `None` for an empty text.
    pub fn named(text: &str) -> Option<Self> {
        (!text.is_empty()).then(|| Self::new(text))
    }

    /// `None` for the empty id.
    pub fn non_empty(self) -> Option<Self> {
        (!self.is_empty()).then_some(self)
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
