//! Follows what changed in the world, so that work on many things that stand still costs nothing.
//!
//! The entities are followed 64 at a time, as the pools hold them: a block counts as changed when one component of one of
//! its entities was added, removed or changed. Whoever follows does again what it does for each entity of the block, and
//! that must change nothing for those that stayed the same.

use std::ops::Range;

use crate::entity::EntityId;
use crate::pool::BLOCK;

/// 64 entities with indices side by side.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub struct EntityBlock(pub(crate) usize);

impl EntityBlock {
    pub fn of(entity: EntityId) -> Self {
        Self(entity.index as usize / BLOCK)
    }
    pub fn indices(self) -> Range<u32> {
        let first = (self.0 * BLOCK) as u32;
        first..first + BLOCK as u32
    }
}

/// Knows how often something changed in each block.
pub trait Changing {
    /// All blocks after these never changed.
    fn revised_blocks(&self) -> usize;
    fn block_revision(&self, block: usize) -> u64;
}

/// How far someone has followed the changes. A new one has seen nothing, so that everything there is counts as changed.
#[derive(Clone, Debug, Default)]
pub struct SeenChanges {
    blocks: Vec<u64>,
}

impl SeenChanges {
    /// The blocks, in rising order, in which one of the sources changed since the last call. Always ask with the same
    /// sources.
    pub fn take_changed(&mut self, sources: &[&dyn Changing]) -> Vec<EntityBlock> {
        let count = sources.iter().map(|source| source.revised_blocks()).max();
        let count = count.unwrap_or(0).max(self.blocks.len());
        self.blocks.resize(count, 0);
        let mut changed = Vec::new();
        for (block, seen) in self.blocks.iter_mut().enumerate() {
            let now = sources.iter().map(|it| it.block_revision(block)).sum();
            if std::mem::replace(seen, now) != now {
                changed.push(EntityBlock(block));
            }
        }
        changed
    }
}
