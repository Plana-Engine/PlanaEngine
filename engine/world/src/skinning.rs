use std::sync::Arc;

use plana_core::math::Mat4;

/// The skinning matrices of one pose. A copy costs nothing and shares them, so what was made from one palette can be
/// kept for another that `is_same_pose`.
#[derive(Clone, Debug, Default)]
pub struct SkinningPalette(Arc<Vec<Mat4>>);

impl SkinningPalette {
    pub fn matrices(&self) -> &[Mat4] {
        &self.0
    }
    /// To write a new pose over the old matrices, whose copies keep theirs.
    pub fn edit(&mut self) -> &mut Vec<Mat4> {
        Arc::make_mut(&mut self.0)
    }
    pub fn is_same_pose(&self, other: &Self) -> bool {
        Arc::ptr_eq(&self.0, &other.0)
    }
}
