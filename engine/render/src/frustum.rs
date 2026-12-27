use plana_core::math::{Mat4, Vec3, Vec4};

/// The sides of what a camera or a light sees. Their normals point inside.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Frustum(pub [Vec4; 6]);

impl Frustum {
    const NEAR: usize = 4;

    /// Of a projection with depths from 0 to 1.
    pub fn new(view_projection: &Mat4) -> Self {
        let columns = &view_projection.0;
        let row = |r: usize| Vec4::from(std::array::from_fn(|c| columns[c][r]));
        let (x, y, z, w) = (row(0), row(1), row(2), row(3));
        let planes = [w + x, w - x, w + y, w - y, z, w - z];
        Self(planes.map(|plane| {
            let length = plane.truncate().length();
            if length > 1e-6 {
                plane * (1.0 / length)
            } else {
                plane
            }
        }))
    }

    /// Sees everything on its near side, for casters between the light and what it shines on.
    pub fn without_near_side(mut self) -> Self {
        self.0[Self::NEAR] = Vec4::new(0.0, 0.0, 0.0, 1.0);
        self
    }

    pub fn sees(&self, sphere: Vec4) -> bool {
        let distance = |plane: &Vec4| plane.truncate().dot(sphere.truncate()) + plane.w;
        self.0.iter().all(|plane| distance(plane) >= -sphere.w)
    }

    /// The shadow falls away from the sun without end, so a plane rules it out only when the shadow also leads away
    /// from it.
    pub fn sees_sun_shadow(&self, sphere: Vec4, to_sun: Vec3) -> bool {
        !self.0.iter().any(|plane| {
            plane.truncate().dot(sphere.truncate()) + plane.w < -sphere.w
                && plane.truncate().dot(to_sun) >= 0.0
        })
    }

    pub fn to_arrays(self) -> [[f32; 4]; 6] {
        self.0.map(|value| value.to_array())
    }
}
