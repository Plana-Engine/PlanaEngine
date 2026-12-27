//! Vectors, quaternions and matrices are those of glam. Beside them stand the angles and places of the engine: -Z
//! (`Vec3::NEG_Z`) is forward, +X right and +Y up, and rotations by a positive yaw turn left.

use std::ops::Add;

use glam::EulerRot;

use crate::angle::Radians;

pub use glam::camera::rh::proj::directx::{orthographic, perspective};
pub use glam::camera::rh::view::look_to_mat4;
pub use glam::{DVec2, DVec3, FloatExt, Mat3, Mat4, Quat, Vec2, Vec3, Vec4};

/// The same angle, from -π to π.
pub fn wrap_signed_rad(angle_rad: f32) -> f32 {
    Radians(angle_rad).wrap_signed().0
}

/// How much of the way to its target a value goes in one step; the same speed at every step length.
pub fn smoothing_blend(rate_per_sec: f32, delta_sec: f32) -> f32 {
    1.0 - (-rate_per_sec * delta_sec).exp()
}

/// The direction at a yaw, level with the ground. Yaw 0 faces forward (-Z), a positive one turns left.
pub fn yaw_forward(yaw_rad: f32) -> Vec3 {
    Vec3::new(-yaw_rad.sin(), 0.0, -yaw_rad.cos())
}
pub fn yaw_right(yaw_rad: f32) -> Vec3 {
    Vec3::new(yaw_rad.cos(), 0.0, -yaw_rad.sin())
}
pub fn yaw_pitch_forward(yaw_rad: f32, pitch_rad: f32) -> Vec3 {
    let level = yaw_forward(yaw_rad) * pitch_rad.cos();
    Vec3::new(level.x, pitch_rad.sin(), level.z)
}
pub fn yaw_rad_of(direction: Vec3) -> f32 {
    (0.0 - direction.x).atan2(0.0 - direction.z)
}
/// The same as (x, z).
pub fn yaw_forward_xz(yaw_rad: f32) -> Vec2 {
    Vec2::new(-yaw_rad.sin(), -yaw_rad.cos())
}
pub fn yaw_rad_of_xz(direction: Vec2) -> f32 {
    (0.0 - direction.x).atan2(0.0 - direction.y)
}

/// Unlike `normalize_or` of glam it also takes the fallback for a length below a millionth: that much is left by rounding
/// where two directions should cancel out, and it points anywhere.
pub fn safe_normalize(direction: Vec3, fallback: Vec3) -> Vec3 {
    let length_squared = direction.dot(direction);
    if !length_squared.is_finite() || length_squared <= 1e-12 {
        fallback
    } else {
        direction / length_squared.sqrt()
    }
}

/// The rotation at unit length; none for one that is zero or not finite, which glam would turn into NaN.
pub fn normalize_or_identity(rotation: Quat) -> Quat {
    let length_squared = rotation.length_squared();
    if !length_squared.is_finite() || length_squared <= 1e-8 {
        Quat::IDENTITY
    } else {
        rotation / length_squared.sqrt()
    }
}

/// The smallest turn from one unit vector to another. `Quat::from_rotation_arc` makes no turn at all below 0.03 degrees,
/// which moves a planted foot by a third of a millimeter.
pub fn shortest_arc_rotation(from: Vec3, to: Vec3) -> Quat {
    let cos = from.dot(to);
    if cos <= -1.0 + 1e-6 {
        return Quat::from_rotation_arc(from, -from);
    }
    Quat::from_vec4(from.cross(to).extend(1.0 + cos)).normalize()
}

/// Turns forward (-Z) to that direction without rolling; no turn for a direction without a length.
pub fn rotation_facing(forward: Vec3) -> Quat {
    let length_squared = forward.dot(forward);
    if !length_squared.is_finite() || length_squared <= 1e-12 {
        return Quat::IDENTITY;
    }
    let back = -forward / length_squared.sqrt();
    let up_hint = if back.y.abs() > 0.9999 {
        Vec3::NEG_Z
    } else {
        Vec3::Y
    };
    let right = up_hint.cross(back).normalize();
    let up = back.cross(right);
    Quat::from_mat3(&Mat3::from_cols(right, up, back))
}

/// The rotation in a stretched or mirrored matrix, and none in one that is flat, where glam would answer NaN.
pub fn extract_rotation(matrix: &Mat4) -> Quat {
    let mut axes = Mat3::from_mat4(*matrix);
    for axis in [&mut axes.x_axis, &mut axes.y_axis, &mut axes.z_axis] {
        let scale = axis.length();
        if scale <= 1e-6 {
            return Quat::IDENTITY;
        }
        *axis /= scale;
    }
    if axes.determinant() < 0.0 {
        axes.x_axis = -axes.x_axis;
    }
    Quat::from_mat3(&axes)
}

/// A place in the world in meters; f64, so that it stays exact far from the origin.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct WorldPosition {
    pub x: f64,
    pub y: f64,
    pub z: f64,
}

impl WorldPosition {
    pub const fn new(x: f64, y: f64, z: f64) -> Self {
        Self { x, y, z }
    }
    pub fn distance_squared_to(self, other: Self) -> f64 {
        let offset = self.offset_from(other);
        offset.dot(offset)
    }
    pub fn distance_to(self, other: Self) -> f64 {
        self.distance_squared_to(other).sqrt()
    }
    pub fn offset_from(self, origin: Self) -> DVec3 {
        DVec3::new(self.x - origin.x, self.y - origin.y, self.z - origin.z)
    }
    #[must_use]
    pub fn translated(self, delta: Vec3) -> Self {
        self + delta.as_dvec3()
    }
}

impl Add<DVec3> for WorldPosition {
    type Output = Self;
    fn add(self, delta: DVec3) -> Self {
        Self {
            x: self.x + delta.x,
            y: self.y + delta.y,
            z: self.z + delta.z,
        }
    }
}

/// Turns by the yaw, then the pitch, then the roll, as scene files write a rotation.
pub fn quat_from_pitch_yaw_roll_deg(degrees: Vec3) -> Quat {
    let radians = degrees.map(f32::to_radians);
    Quat::from_euler(EulerRot::YXZ, radians.y, radians.x, radians.z)
}

pub fn pitch_yaw_roll_deg_of(rotation: Quat) -> Vec3 {
    let (yaw, pitch, roll) = rotation.normalize().to_euler(EulerRot::YXZ);
    Vec3::new(pitch, yaw, roll).map(f32::to_degrees)
}
