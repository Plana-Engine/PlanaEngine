use std::sync::Arc;
use std::sync::atomic::{AtomicU64, Ordering};

use plana_core::math::Mat4;

/// The skinning matrices of one pose. A copy costs nothing and shares them, so what was made from one palette can be
/// kept for another of the same `revision`.
#[derive(Debug, Default)]
pub struct SkinningPalette {
    /// None before the first pose: every entity has a palette, most have no skeleton.
    matrices: Option<Arc<Vec<Mat4>>>,
    /// The memory of an earlier pose, for the next one once no copy shows it any more.
    spare: Option<Arc<Vec<Mat4>>>,
    revision: u64,
}

impl Clone for SkinningPalette {
    fn clone(&self) -> Self {
        Self {
            matrices: self.matrices.clone(),
            spare: None,
            revision: self.revision,
        }
    }
}

impl SkinningPalette {
    pub fn matrices(&self) -> &[Mat4] {
        self.matrices.as_ref().map_or(&[], |matrices| matrices)
    }
    /// The same for palettes that hold the same pose.
    pub fn revision(&self) -> u64 {
        self.revision
    }

    /// To write a new pose over the old matrices, whose copies keep theirs.
    pub fn edit(&mut self) -> &mut Vec<Mat4> {
        static LAST_REVISION: AtomicU64 = AtomicU64::new(0);
        self.revision = LAST_REVISION.fetch_add(1, Ordering::Relaxed) + 1;
        let matrices = self.matrices.get_or_insert_default();
        if Arc::get_mut(matrices).is_none() {
            let spare = self.spare.get_or_insert_default();
            Arc::make_mut(spare).clone_from(matrices);
            std::mem::swap(matrices, spare);
        }
        Arc::make_mut(matrices)
    }
}
