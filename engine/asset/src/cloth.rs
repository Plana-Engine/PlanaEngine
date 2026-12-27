//! The hanging cloth of a model: a skirt or a coat that the animation simulates instead of hanging it on its bones.

use plana_core::bail;
use plana_core::error::Result;
use plana_core::math::{Mat4, Vec3};

use crate::format::{ClothVertex, Container, SkinnedVertex, UnderlayPoint, chunk};

/// Its vertices move the drawn mesh as joints that come after those of the skeleton.
#[derive(Clone, Debug, Default)]
pub struct Cloth {
    pub vertices: Vec<ClothVertex>,
    pub triangles: Vec<[u32; 3]>,
    /// What the cloth covers and must stay outside of.
    pub underlay: Vec<UnderlayPoint>,
}

impl Cloth {
    pub fn is_empty(&self) -> bool {
        self.vertices.is_empty()
    }

    pub(crate) fn read(container: &Container, joint_count: u32) -> Result<Self> {
        let cloth = Self {
            vertices: container.optional_array(chunk::CLOTH_VERTICES)?,
            triangles: container.optional_array(chunk::CLOTH_TRIANGLES)?,
            underlay: container.optional_array(chunk::CLOTH_UNDERLAY)?,
        };
        let vertices = cloth.vertices.iter();
        let points =
            vertices.map(|vertex| (vertex.position_m, vertex.hanging_length_m, vertex.skin));
        let underlay = cloth.underlay.iter();
        let points =
            points.chain(underlay.map(|under| (under.position_m, under.gap_m, under.skin)));
        for (position_m, distance_m, skin) in points {
            if !Vec3::from(position_m).is_finite() || !distance_m.is_finite() {
                bail!("a cloth point is not finite");
            }
            if skin
                .joints
                .iter()
                .any(|&joint| u32::from(joint) >= joint_count)
            {
                bail!("a cloth point names a joint past the skeleton");
            }
        }
        let corners = cloth.triangles.iter().flatten();
        if corners
            .max()
            .is_some_and(|&last| last as usize >= cloth.vertices.len())
        {
            bail!("a cloth triangle names a vertex past the cloth");
        }
        Ok(cloth)
    }
}

impl SkinnedVertex {
    /// Where the joints take a point that this skin holds.
    pub fn blend(&self, skinning_matrices: &[Mat4]) -> Mat4 {
        let influences = self.joints.iter().zip(self.weights);
        influences
            .filter(|&(_, weight)| weight > 0)
            .map(|(&joint, weight)| {
                skinning_matrices[usize::from(joint)] * (f32::from(weight) / 65535.0)
            })
            .fold(Mat4::ZERO, |sum, part| sum + part)
    }
}

/// How far along `direction` a line from `start` crosses the triangle, and the corners' shares of the point there.
pub fn cross_triangle(
    start: Vec3,
    direction: Vec3,
    [a, b, c]: [Vec3; 3],
) -> Option<(f32, [f32; 3])> {
    let (ab, ac) = (b - a, c - a);
    let across = direction.cross(ac);
    let determinant = ab.dot(across);
    if determinant.abs() < 1e-12 {
        return None;
    }
    let from_a = start - a;
    let share_b = from_a.dot(across) / determinant;
    let other = from_a.cross(ab);
    let share_c = direction.dot(other) / determinant;
    let is_inside = share_b >= 0.0 && share_c >= 0.0 && share_b + share_c <= 1.0;
    is_inside.then(|| {
        (
            ac.dot(other) / determinant,
            [1.0 - share_b - share_c, share_b, share_c],
        )
    })
}
