//! Copies of blocks of the world for a snapshot. What did not change since the last one is not copied again.

use std::cell::RefCell;
use std::rc::{Rc, Weak};

/// The copy of the last revision that was saved, for as long as a snapshot holds it.
pub(crate) struct SavedCopy<T> {
    revision: u64,
    copy: Weak<T>,
}

impl<T> Default for SavedCopy<T> {
    fn default() -> Self {
        Self {
            revision: 0,
            copy: Weak::new(),
        }
    }
}

impl<T> SavedCopy<T> {
    /// `make` makes the copy, or `None` when there is nothing to copy.
    pub fn save(&mut self, revision: u64, make: impl FnOnce() -> Option<T>) -> Option<Rc<T>> {
        let same = self.copy.upgrade().filter(|_| self.revision == revision);
        let saved = same.or_else(|| make().map(Rc::new));
        *self = Self {
            revision,
            copy: saved.as_ref().map_or_else(Weak::new, Rc::downgrade),
        };
        saved
    }
}

/// Of each block.
pub(crate) struct SavedBlocks<B>(RefCell<Vec<SavedCopy<B>>>);

impl<B> Default for SavedBlocks<B> {
    fn default() -> Self {
        Self(RefCell::default())
    }
}
/// A copy of the world has copies of its own.
impl<B> Clone for SavedBlocks<B> {
    fn clone(&self) -> Self {
        Self::default()
    }
}

impl<B> SavedBlocks<B> {
    /// `copy` makes the copy of a block, or `None` for one with nothing in it.
    pub fn save(
        &self,
        count: usize,
        revision: impl Fn(usize) -> u64,
        copy: impl Fn(usize) -> Option<B>,
    ) -> Vec<Option<Rc<B>>> {
        let mut known = self.0.borrow_mut();
        known.resize_with(count, Default::default);
        let save = |(block, known): (usize, &mut SavedCopy<B>)| {
            known.save(revision(block), || copy(block))
        };
        known.iter_mut().enumerate().map(save).collect()
    }
}
