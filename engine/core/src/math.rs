//! Vectors, quaternions and matrices are those of glam. Beside them stand the angles and places of the engine: -Z
//! (`Vec3::NEG_Z`) is forward, +X right and +Y up, and rotations by a positive yaw turn left.

use std::ops::{Add, Mul};

pub use glam::camera::rh::proj::directx::{orthographic, perspective};
pub use glam::camera::rh::view::look_to_mat4;
pub use glam::{DVec2, DVec3, Mat3, Mat4, Quat, Vec2, Vec3, Vec4};

/// The smaller one, and `a` when either is NaN.
pub fn min<T: PartialOrd>(a: T, b: T) -> T {
    if b < a { b } else { a }
}
/// The larger one, and `a` when either is NaN.
pub fn max<T: PartialOrd>(a: T, b: T) -> T {
    if a < b { b } else { a }
}
/// A NaN stays a NaN, and NaN limits do not limit.
pub fn clamp(value: f32, low: f32, high: f32) -> f32 {
    if value < low {
        low
    } else if high < value {
        high
    } else {
        value
    }
}

/// `from` at 0, `to` at 1.
pub fn mix<T: Add<Output = T> + Mul<f32, Output = T>>(from: T, to: T, alpha: f32) -> T {
    from * (1.0 - alpha) + to * alpha
}

/// What is left of `value` after the nearest whole number of `divisor`, as in C.
pub fn remainder(value: f32, divisor: f32) -> f32 {
    let (value, divisor) = (f64::from(value), f64::from(divisor));
    (value - (value / divisor).round_ties_even() * divisor) as f32
}

/// The same angle, from -π to π.
pub fn wrap_signed_rad(angle_rad: f32) -> f32 {
    remainder(angle_rad, std::f32::consts::TAU)
}

/// How much of the way to its target a value goes in one step; the same speed at every step length.
pub fn smoothing_blend(rate_per_sec: f32, delta_sec: f32) -> f32 {
    1.0 - (-rate_per_sec * delta_sec).exp()
}

/// The mix of both, exactly `a` at 0 and `b` at 1.
pub fn lerp(a: f32, b: f32, t: f32) -> f32 {
    if (a <= 0.0 && b >= 0.0) || (a >= 0.0 && b <= 0.0) {
        return t * b + (1.0 - t) * a;
    }
    if t == 1.0 {
        return b;
    }
    let x = a + t * (b - a);
    if (t > 1.0) == (b > a) {
        if b < x { x } else { b }
    } else if x < b {
        x
    } else {
        b
    }
}

/// 0 up to `low`, 1 from `high` on, with a soft start and end.
pub fn smoothstep(low: f32, high: f32, value: f32) -> f32 {
    let t = min(max((value - low) / (high - low), 0.0), 1.0);
    t * t * (3.0 - 2.0 * t)
}

pub fn move_toward(value: f32, target: f32, step: f32) -> f32 {
    if value < target {
        (value + step).min(target)
    } else {
        (value - step).max(target)
    }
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

/// Where a line crosses the plane of a triangle: `origin + direction * along`, which is `a + (b - a) * u + (c - a) * v`.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct TrianglePlaneHit {
    pub along: f32,
    pub u: f32,
    pub v: f32,
    /// Positive where the line meets the counterclockwise side, 0 where it runs along the plane.
    pub determinant: f32,
}
impl TrianglePlaneHit {
    pub fn is_inside(&self) -> bool {
        self.determinant != 0.0 && self.u >= 0.0 && self.v >= 0.0 && self.u + self.v <= 1.0
    }
}
/// Moller-Trumbore.
pub fn cross_triangle(origin: Vec3, direction: Vec3, [a, b, c]: [Vec3; 3]) -> TrianglePlaneHit {
    let (edge1, edge2) = (b - a, c - a);
    let p = direction.cross(edge2);
    let determinant = edge1.dot(p);
    if determinant == 0.0 {
        return TrianglePlaneHit::default();
    }
    let from_a = origin - a;
    let q = from_a.cross(edge1);
    TrianglePlaneHit {
        along: edge2.dot(q) / determinant,
        u: from_a.dot(p) / determinant,
        v: direction.dot(q) / determinant,
        determinant,
    }
}

pub fn safe_normalize(direction: Vec3, fallback: Vec3) -> Vec3 {
    let length_squared = direction.dot(direction);
    if !length_squared.is_finite() || length_squared <= 1e-12 {
        fallback
    } else {
        direction / length_squared.sqrt()
    }
}

/// Identity for a zero rotation; a NaN stays a NaN.
pub fn normalize_or_identity(rotation: Quat) -> Quat {
    let length_squared = rotation.dot(rotation);
    if length_squared <= 1e-8 {
        Quat::IDENTITY
    } else {
        rotation / length_squared.sqrt()
    }
}

pub fn safe_normalize_quat(rotation: Quat) -> Quat {
    if rotation.dot(rotation).is_finite() {
        normalize_or_identity(rotation)
    } else {
        Quat::IDENTITY
    }
}

pub fn shortest_arc_rotation(from_unit: Vec3, to_unit: Vec3) -> Quat {
    let cos_angle = from_unit.dot(to_unit);
    if cos_angle <= -1.0 + 1e-6 {
        let mut axis = Vec3::X.cross(from_unit);
        if axis.dot(axis) < 1e-6 {
            axis = Vec3::Y.cross(from_unit);
        }
        axis = axis.normalize();
        return Quat::from_xyzw(axis.x, axis.y, axis.z, 0.0);
    }
    let axis = from_unit.cross(to_unit);
    Quat::from_xyzw(axis.x, axis.y, axis.z, 1.0 + cos_angle).normalize()
}

pub fn slerp_shortest(a: Quat, b: Quat, alpha: f32) -> Quat {
    normalize_or_identity(a.slerp(b, alpha.clamp(0.0, 1.0)))
}

/// The rotation that a matrix without scale has. Of the two quaternions that turn alike it is the one whose largest
/// component is positive.
pub fn rotation_of(axes: &Mat3) -> Quat {
    let rotation = Quat::from_mat3(axes).normalize();
    let components = rotation.to_array();
    let largest = components.into_iter().reduce(|largest, component| {
        if component.abs() > largest.abs() {
            component
        } else {
            largest
        }
    });
    if largest < Some(0.0) {
        -rotation
    } else {
        rotation
    }
}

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
    rotation_of(&Mat3::from_cols(right, up, back))
}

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
    rotation_of(&axes)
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

pub fn quat_from_pitch_yaw_roll_deg(degrees: Vec3) -> Quat {
    let radians = degrees * 0.017_453_292_f32;
    Quat::from_axis_angle(Vec3::new(0.0, 1.0, 0.0), radians.y)
        * Quat::from_axis_angle(Vec3::new(1.0, 0.0, 0.0), radians.x)
        * Quat::from_axis_angle(Vec3::new(0.0, 0.0, 1.0), radians.z)
}

pub fn pitch_yaw_roll_deg_of(rotation: Quat) -> Vec3 {
    let q = rotation.normalize();
    let (w, x, y, z) = (
        f64::from(q.w),
        f64::from(q.x),
        f64::from(q.y),
        f64::from(q.z),
    );
    // Column, row of the rotation matrix.
    let m21 = 2.0 * (y * z - w * x);
    let m20 = 2.0 * (x * z + w * y);
    let m22 = 1.0 - 2.0 * (x * x + y * y);
    let m01 = 2.0 * (x * y + w * z);
    let m11 = 1.0 - 2.0 * (x * x + z * z);
    let m02 = 2.0 * (x * z - w * y);
    let m00 = 1.0 - 2.0 * (y * y + z * z);
    let sin_pitch = (-m21).clamp(-1.0, 1.0);
    let (yaw, roll) = if sin_pitch.abs() < 0.999_999_9 {
        (m20.atan2(m22), m01.atan2(m11))
    } else {
        ((-m02).atan2(m00), 0.0)
    };
    DVec3::new(
        sin_pitch.asin().to_degrees(),
        yaw.to_degrees(),
        roll.to_degrees(),
    )
    .as_vec3()
}
