use plana_core::math::{Mat4, Vec2, Vec3, WorldPosition};

/// The size of the view in a plane at a depth: `half_slope * depth + half_offset`.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct ViewShape {
    pub half_slope: Vec2,
    pub half_offset: Vec2,
}

impl ViewShape {
    pub fn half_extent_at(self, depth: f32) -> Vec2 {
        self.half_slope * depth + self.half_offset
    }
    /// The smallest depth that a place in the view can have at this distance from the camera.
    pub fn nearest_depth_at_distance(self, distance: f32) -> f32 {
        (distance - self.half_offset.length()) / (1.0 + self.half_slope.dot(self.half_slope)).sqrt()
    }
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct ViewRay {
    /// Of its start from the camera; zero in a perspective view.
    pub origin_offset: Vec3,
    pub direction: Vec3,
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub enum Projection {
    Perspective { fov_y_radians: f32 },
    Orthographic { height_m: f32 },
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Camera {
    pub world_origin: WorldPosition,
    pub forward: Vec3,
    pub up: Vec3,
    pub projection: Projection,
    pub aspect_ratio: f32,
    pub near_plane_m: f32,
    pub far_plane_m: f32,
}

impl Default for Camera {
    fn default() -> Self {
        Self {
            world_origin: WorldPosition::new(0.0, 1.6, 3.6),
            forward: Vec3::new(0.0, -0.40, -1.0).normalize(),
            up: Vec3::UP,
            projection: Projection::Perspective {
                fov_y_radians: 55.0_f32.to_radians(),
            },
            aspect_ratio: 16.0 / 9.0,
            near_plane_m: 0.1,
            far_plane_m: 1000.0,
        }
    }
}

impl Camera {
    fn safe_aspect_ratio(&self) -> f32 {
        if self.aspect_ratio > 0.0001 {
            self.aspect_ratio
        } else {
            1.0
        }
    }

    pub fn is_orthographic(&self) -> bool {
        matches!(self.projection, Projection::Orthographic { .. })
    }

    pub fn view_shape(&self) -> ViewShape {
        let of_height = |half: f32| Vec2::new(half * self.safe_aspect_ratio(), half);
        match self.projection {
            Projection::Orthographic { height_m } => ViewShape {
                half_offset: of_height(0.5 * height_m),
                ..ViewShape::default()
            },
            Projection::Perspective { fov_y_radians } => ViewShape {
                half_slope: of_height((fov_y_radians * 0.5).tan()),
                ..ViewShape::default()
            },
        }
    }

    pub fn camera_relative_view(&self) -> Mat4 {
        Mat4::look_to_rh(Vec3::ZERO, self.forward, self.up)
    }

    pub fn projection_matrix(&self) -> Mat4 {
        let (near, far) = (self.near_plane_m, self.far_plane_m);
        match self.projection {
            Projection::Orthographic { .. } => {
                let half = self.view_shape().half_offset;
                Mat4::orthographic_rh(-half.x, half.x, -half.y, half.y, near, far)
            }
            Projection::Perspective { fov_y_radians } => {
                Mat4::perspective_rh(fov_y_radians, self.safe_aspect_ratio(), near, far)
            }
        }
    }

    pub fn camera_relative_view_projection(&self) -> Mat4 {
        self.projection_matrix() * self.camera_relative_view()
    }

    pub fn view_ray(&self, ndc: Vec2) -> ViewRay {
        let forward = self.forward.normalize();
        let right = forward.cross(self.up).normalize();
        let up = right.cross(forward);
        let shape = self.view_shape();
        let across = |half: Vec2| right * ndc.x * half.x + up * ndc.y * half.y;
        ViewRay {
            origin_offset: across(shape.half_offset),
            direction: (forward + across(shape.half_slope)).normalize(),
        }
    }
}

/// The view through a face of a cube map, in the order of the faces of a cube texture.
pub fn cube_face_view(face: u32, eye: Vec3) -> Mat4 {
    let (direction, up) = match face {
        0 => (Vec3::RIGHT, Vec3::UP),
        1 => (-Vec3::RIGHT, Vec3::UP),
        2 => (Vec3::UP, -Vec3::FORWARD),
        3 => (-Vec3::UP, -Vec3::FORWARD),
        4 => (-Vec3::FORWARD, Vec3::UP),
        _ => (Vec3::FORWARD, Vec3::UP),
    };
    Mat4::look_to_rh(eye, direction, up)
}
