//! Copies of blocks of the world for a snapshot. What did not change since the last one is not copied again.

use std::cell::RefCell;
use std::rc::{Rc, Weak};

/// Which copy of each block is of which revision, for as long as a snapshot holds the copy.
pub(crate) struct SavedBlocks<B>(RefCell<Vec<(u64, Weak<B>)>>);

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
        let save = |(block, known): (usize, &mut (u64, Weak<B>))| {
            let revision = revision(block);
            let same = known.1.upgrade().filter(|_| known.0 == revision);
            let saved = same.or_else(|| copy(block).map(Rc::new));
            *known = (
                revision,
                saved.as_ref().map_or_else(Weak::new, Rc::downgrade),
            );
            saved
        };
        known.iter_mut().enumerate().map(save).collect()
    }
}
