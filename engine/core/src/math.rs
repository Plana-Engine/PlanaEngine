//! Vectors, quaternions and matrices with exactly the arithmetic of the engine's glm, operation by operation, so that
//! both cookers write the same bytes.

use bytemuck::{Pod, Zeroable};
use std::ops::{Add, AddAssign, Div, DivAssign, Index, IndexMut, Mul, Neg, Sub, SubAssign};

/// The smaller one as C++ `std::min(a, b)` finds it: `a` when either is NaN.
pub fn min<T: PartialOrd>(a: T, b: T) -> T {
    if b < a { b } else { a }
}
/// The larger one as C++ `std::max(a, b)` finds it: `a` when either is NaN.
pub fn max<T: PartialOrd>(a: T, b: T) -> T {
    if a < b { b } else { a }
}
/// As C++ `std::clamp` does it: a NaN stays a NaN, and NaN limits do not limit.
pub fn clamp(value: f32, low: f32, high: f32) -> f32 {
    if value < low {
        low
    } else if high < value {
        high
    } else {
        value
    }
}

macro_rules! vector {
    ($name:ident, $scalar:ty, $count:literal, $($field:ident $index:literal),*) => {
        #[derive(Clone, Copy, Debug, Default, PartialEq, Pod, Zeroable)]
        #[repr(C)]
        pub struct $name { $(pub $field: $scalar),* }

        impl $name {
            pub const ZERO: Self = Self { $($field: 0.0),* };
            pub const fn new($($field: $scalar),*) -> Self { Self { $($field),* } }
            pub const fn splat(value: $scalar) -> Self { Self { $($field: value),* } }
            pub fn to_array(self) -> [$scalar; $count] { [$(self.$field),*] }
            pub fn length(self) -> $scalar { self.dot(self).sqrt() }
            #[must_use]
            pub fn normalize(self) -> Self { self * (1.0 / self.dot(self).sqrt()) }
            #[must_use]
            pub fn min(self, other: Self) -> Self { Self { $($field: min(self.$field, other.$field)),* } }
            #[must_use]
            pub fn max(self, other: Self) -> Self { Self { $($field: max(self.$field, other.$field)),* } }
            #[must_use]
            pub fn abs(self) -> Self { Self { $($field: self.$field.abs()),* } }
            pub fn is_finite(self) -> bool { true $(&& self.$field.is_finite())* }
        }
        impl From<[$scalar; $count]> for $name {
            fn from(values: [$scalar; $count]) -> Self { Self { $($field: values[$index]),* } }
        }
        impl Add for $name { type Output = Self; fn add(self, o: Self) -> Self { Self { $($field: self.$field + o.$field),* } } }
        impl Sub for $name { type Output = Self; fn sub(self, o: Self) -> Self { Self { $($field: self.$field - o.$field),* } } }
        impl Mul for $name { type Output = Self; fn mul(self, o: Self) -> Self { Self { $($field: self.$field * o.$field),* } } }
        impl Mul<$scalar> for $name { type Output = Self; fn mul(self, s: $scalar) -> Self { Self { $($field: self.$field * s),* } } }
        impl Div for $name { type Output = Self; fn div(self, o: Self) -> Self { Self { $($field: self.$field / o.$field),* } } }
        impl Div<$scalar> for $name { type Output = Self; fn div(self, s: $scalar) -> Self { Self { $($field: self.$field / s),* } } }
        impl Neg for $name { type Output = Self; fn neg(self) -> Self { Self { $($field: -self.$field),* } } }
        impl AddAssign for $name { fn add_assign(&mut self, o: Self) { *self = *self + o; } }
        impl SubAssign for $name { fn sub_assign(&mut self, o: Self) { *self = *self - o; } }
        impl DivAssign<$scalar> for $name { fn div_assign(&mut self, s: $scalar) { *self = *self / s; } }
        impl Index<usize> for $name {
            type Output = $scalar;
            fn index(&self, index: usize) -> &$scalar {
                match index { $($index => &self.$field,)* _ => panic!("a vector has no component {index}") }
            }
        }
        impl IndexMut<usize> for $name {
            fn index_mut(&mut self, index: usize) -> &mut $scalar {
                match index { $($index => &mut self.$field,)* _ => panic!("a vector has no component {index}") }
            }
        }
    };
}
vector!(Vec2, f32, 2, x 0, y 1);
vector!(Vec3, f32, 3, x 0, y 1, z 2);
vector!(Vec4, f32, 4, x 0, y 1, z 2, w 3);
vector!(DVec2, f64, 2, x 0, y 1);
vector!(DVec3, f64, 3, x 0, y 1, z 2);

impl Vec2 {
    pub const fn extend(self, z: f32) -> Vec3 {
        Vec3::new(self.x, self.y, z)
    }
    pub fn as_dvec2(self) -> DVec2 {
        DVec2::new(f64::from(self.x), f64::from(self.y))
    }
    pub fn dot(self, o: Self) -> f32 {
        self.x * o.x + self.y * o.y
    }
    #[must_use]
    pub fn normalize_or_zero(self) -> Self {
        let length = self.length();
        if length > 0.0 {
            self / length
        } else {
            Self::ZERO
        }
    }
    #[must_use]
    pub fn ceil(self) -> Self {
        Self::new(self.x.ceil(), self.y.ceil())
    }
    #[must_use]
    pub fn clamp(self, low: Self, high: Self) -> Self {
        self.max(low).min(high)
    }
}
impl DVec2 {
    pub fn dot(self, o: Self) -> f64 {
        self.x * o.x + self.y * o.y
    }
}
impl Vec4 {
    pub fn dot(self, o: Self) -> f32 {
        (self.x * o.x + self.y * o.y) + (self.z * o.z + self.w * o.w)
    }
    pub fn xyz(self) -> Vec3 {
        Vec3::new(self.x, self.y, self.z)
    }
}

macro_rules! three_dimensions {
    ($name:ident, $scalar:ty) => {
        impl $name {
            pub fn dot(self, o: Self) -> $scalar {
                self.x * o.x + self.y * o.y + self.z * o.z
            }
            #[must_use]
            pub fn cross(self, o: Self) -> Self {
                Self::new(
                    self.y * o.z - o.y * self.z,
                    self.z * o.x - o.z * self.x,
                    self.x * o.y - o.x * self.y,
                )
            }
        }
    };
}
three_dimensions!(Vec3, f32);
three_dimensions!(DVec3, f64);

impl Vec3 {
    pub const FORWARD: Self = Self::new(0.0, 0.0, -1.0);
    pub const RIGHT: Self = Self::new(1.0, 0.0, 0.0);
    pub const UP: Self = Self::new(0.0, 1.0, 0.0);

    pub fn extend(self, w: f32) -> Vec4 {
        Vec4::new(self.x, self.y, self.z, w)
    }
    pub fn as_dvec3(self) -> DVec3 {
        DVec3::new(f64::from(self.x), f64::from(self.y), f64::from(self.z))
    }
}
impl DVec3 {
    pub fn as_vec3(self) -> Vec3 {
        Vec3::new(self.x as f32, self.y as f32, self.z as f32)
    }
}

#[derive(Clone, Copy, Debug, PartialEq)]
#[repr(C)]
pub struct Quat {
    pub x: f32,
    pub y: f32,
    pub z: f32,
    pub w: f32,
}

impl Default for Quat {
    fn default() -> Self {
        Self::IDENTITY
    }
}

impl Quat {
    pub const IDENTITY: Self = Quat::from_xyzw(0.0, 0.0, 0.0, 1.0);

    pub const fn from_xyzw(x: f32, y: f32, z: f32, w: f32) -> Self {
        Self { x, y, z, w }
    }
    pub fn from_array(v: [f32; 4]) -> Self {
        Self {
            x: v[0],
            y: v[1],
            z: v[2],
            w: v[3],
        }
    }
    pub fn to_array(self) -> [f32; 4] {
        [self.x, self.y, self.z, self.w]
    }
    pub fn from_axis_angle(axis: Vec3, angle_rad: f32) -> Self {
        let v = axis * (angle_rad * 0.5).sin();
        Quat::from_xyzw(v.x, v.y, v.z, (angle_rad * 0.5).cos())
    }
    pub fn dot(self, o: Self) -> f32 {
        (self.w * o.w + self.x * o.x) + (self.y * o.y + self.z * o.z)
    }
    #[must_use]
    pub fn normalize(self) -> Self {
        let length = self.dot(self).sqrt();
        if length <= 0.0 {
            Self::IDENTITY
        } else {
            self * (1.0 / length)
        }
    }
    #[must_use]
    pub fn conjugate(self) -> Self {
        Self::from_xyzw(-self.x, -self.y, -self.z, self.w)
    }
    #[must_use]
    pub fn inverse(self) -> Self {
        self.conjugate() / self.dot(self)
    }
    #[must_use]
    pub fn slerp(self, to: Self, alpha: f32) -> Self {
        let mut to = to;
        let mut cos_theta = self.dot(to);
        if cos_theta < 0.0 {
            to = -to;
            cos_theta = -cos_theta;
        }
        if cos_theta > 1.0 - f32::EPSILON {
            let mix = |x: f32, y: f32| x * (1.0 - alpha) + y * alpha;
            return Quat::from_xyzw(
                mix(self.x, to.x),
                mix(self.y, to.y),
                mix(self.z, to.z),
                mix(self.w, to.w),
            );
        }
        let angle = cos_theta.acos();
        (self * ((1.0 - alpha) * angle).sin() + to * (alpha * angle).sin()) / angle.sin()
    }
}
impl Mul for Quat {
    type Output = Self;
    fn mul(self, q: Self) -> Self {
        let p = self;
        Quat::from_xyzw(
            p.w * q.x + p.x * q.w + p.y * q.z - p.z * q.y,
            p.w * q.y + p.y * q.w + p.z * q.x - p.x * q.z,
            p.w * q.z + p.z * q.w + p.x * q.y - p.y * q.x,
            p.w * q.w - p.x * q.x - p.y * q.y - p.z * q.z,
        )
    }
}
impl Mul<Vec3> for Quat {
    type Output = Vec3;
    fn mul(self, v: Vec3) -> Vec3 {
        let q = Vec3::new(self.x, self.y, self.z);
        let uv = q.cross(v);
        let uuv = q.cross(uv);
        v + ((uv * self.w) + uuv) * 2.0
    }
}
impl Mul<DVec3> for Quat {
    type Output = DVec3;
    fn mul(self, v: DVec3) -> DVec3 {
        let q = Vec3::new(self.x, self.y, self.z).as_dvec3();
        let uv = q.cross(v);
        let uuv = q.cross(uv);
        v + ((uv * f64::from(self.w)) + uuv) * 2.0
    }
}
impl Mul<f32> for Quat {
    type Output = Self;
    fn mul(self, s: f32) -> Self {
        Quat::from_xyzw(self.x * s, self.y * s, self.z * s, self.w * s)
    }
}
impl Div<f32> for Quat {
    type Output = Self;
    fn div(self, s: f32) -> Self {
        Quat::from_xyzw(self.x / s, self.y / s, self.z / s, self.w / s)
    }
}
impl Add for Quat {
    type Output = Self;
    fn add(self, o: Self) -> Self {
        Quat::from_xyzw(self.x + o.x, self.y + o.y, self.z + o.z, self.w + o.w)
    }
}
impl Neg for Quat {
    type Output = Self;
    fn neg(self) -> Self {
        Quat::from_xyzw(-self.x, -self.y, -self.z, -self.w)
    }
}

/// Columns of a 3x3 matrix.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Mat3(pub [Vec3; 3]);

impl Mat3 {
    pub fn from_quat(q: Quat) -> Self {
        let (xx, yy, zz) = (q.x * q.x, q.y * q.y, q.z * q.z);
        let (xz, xy, yz) = (q.x * q.z, q.x * q.y, q.y * q.z);
        let (wx, wy, wz) = (q.w * q.x, q.w * q.y, q.w * q.z);
        Self([
            Vec3::new(1.0 - 2.0 * (yy + zz), 2.0 * (xy + wz), 2.0 * (xz - wy)),
            Vec3::new(2.0 * (xy - wz), 1.0 - 2.0 * (xx + zz), 2.0 * (yz + wx)),
            Vec3::new(2.0 * (xz + wy), 2.0 * (yz - wx), 1.0 - 2.0 * (xx + yy)),
        ])
    }
    pub fn from_mat4(m: &Mat4) -> Self {
        Self([m.0[0].xyz(), m.0[1].xyz(), m.0[2].xyz()])
    }
    pub fn determinant(&self) -> f32 {
        let [a, b, c] = self.0;
        a.x * (b.y * c.z - c.y * b.z) - b.x * (a.y * c.z - c.y * a.z)
            + c.x * (a.y * b.z - b.y * a.z)
    }
    pub fn to_quat(&self) -> Quat {
        let m = &self.0;
        let x = m[0].x - m[1].y - m[2].z;
        let y = m[1].y - m[0].x - m[2].z;
        let z = m[2].z - m[0].x - m[1].y;
        let w = m[0].x + m[1].y + m[2].z;
        let (mut biggest, mut which) = (w, 0);
        for (candidate, index) in [(x, 1), (y, 2), (z, 3)] {
            if candidate > biggest {
                (biggest, which) = (candidate, index);
            }
        }
        let value = (biggest + 1.0).sqrt() * 0.5;
        let mult = 0.25 / value;
        let (dx, dy, dz) = (m[1].z - m[2].y, m[2].x - m[0].z, m[0].y - m[1].x);
        let (sx, sy, sz) = (m[1].z + m[2].y, m[2].x + m[0].z, m[0].y + m[1].x);
        match which {
            0 => Quat::from_xyzw(dx * mult, dy * mult, dz * mult, value),
            1 => Quat::from_xyzw(value, sz * mult, sy * mult, dx * mult),
            2 => Quat::from_xyzw(sz * mult, value, sx * mult, dy * mult),
            _ => Quat::from_xyzw(sy * mult, sx * mult, value, dz * mult),
        }
    }
    #[must_use]
    pub fn inverse(&self) -> Self {
        let m = &self.0;
        let one_over = 1.0 / self.determinant();
        Self([
            Vec3::new(
                m[1].y * m[2].z - m[2].y * m[1].z,
                -(m[0].y * m[2].z - m[2].y * m[0].z),
                m[0].y * m[1].z - m[1].y * m[0].z,
            ) * one_over,
            Vec3::new(
                -(m[1].x * m[2].z - m[2].x * m[1].z),
                m[0].x * m[2].z - m[2].x * m[0].z,
                -(m[0].x * m[1].z - m[1].x * m[0].z),
            ) * one_over,
            Vec3::new(
                m[1].x * m[2].y - m[2].x * m[1].y,
                -(m[0].x * m[2].y - m[2].x * m[0].y),
                m[0].x * m[1].y - m[1].x * m[0].y,
            ) * one_over,
        ])
    }
    #[must_use]
    pub fn transpose(&self) -> Self {
        let [a, b, c] = self.0;
        Self([
            Vec3::new(a.x, b.x, c.x),
            Vec3::new(a.y, b.y, c.y),
            Vec3::new(a.z, b.z, c.z),
        ])
    }
}
impl Mul<Vec3> for Mat3 {
    type Output = Vec3;
    fn mul(self, v: Vec3) -> Vec3 {
        self.0[0] * v.x + self.0[1] * v.y + self.0[2] * v.z
    }
}

/// Columns of a 4x4 matrix.
#[derive(Clone, Copy, Debug, PartialEq, Pod, Zeroable)]
#[repr(C)]
pub struct Mat4(pub [Vec4; 4]);

impl Default for Mat4 {
    fn default() -> Self {
        Self::IDENTITY
    }
}

impl Mat4 {
    pub const IDENTITY: Self = Self([
        Vec4::new(1.0, 0.0, 0.0, 0.0),
        Vec4::new(0.0, 1.0, 0.0, 0.0),
        Vec4::new(0.0, 0.0, 1.0, 0.0),
        Vec4::new(0.0, 0.0, 0.0, 1.0),
    ]);

    pub fn from_cols_array(v: &[f32; 16]) -> Self {
        Self(std::array::from_fn(|c| {
            Vec4::new(v[c * 4], v[c * 4 + 1], v[c * 4 + 2], v[c * 4 + 3])
        }))
    }
    pub fn to_cols_array(&self) -> [f32; 16] {
        std::array::from_fn(|i| self.0[i / 4][i % 4])
    }
    pub fn from_quat(q: Quat) -> Self {
        let m = Mat3::from_quat(q).0;
        Self([
            m[0].extend(0.0),
            m[1].extend(0.0),
            m[2].extend(0.0),
            Vec4::new(0.0, 0.0, 0.0, 1.0),
        ])
    }
    /// Scales, then rotates, then moves.
    pub fn from_scale_rotation_translation(scale: Vec3, rotation: Quat, translation: Vec3) -> Self {
        let mut m = Self::from_quat(rotation);
        m.0[0] = m.0[0] * scale.x;
        m.0[1] = m.0[1] * scale.y;
        m.0[2] = m.0[2] * scale.z;
        m.0[3] = translation.extend(1.0);
        m
    }
    pub fn from_translation(translation: Vec3) -> Self {
        let mut m = Self::IDENTITY;
        m.0[3] = translation.extend(1.0);
        m
    }
    /// The view from `eye` along `direction`.
    pub fn look_to_rh(eye: Vec3, direction: Vec3, up: Vec3) -> Self {
        let forward = direction.normalize();
        let right = forward.cross(up).normalize();
        let up = right.cross(forward);
        Self([
            Vec4::new(right.x, up.x, -forward.x, 0.0),
            Vec4::new(right.y, up.y, -forward.y, 0.0),
            Vec4::new(right.z, up.z, -forward.z, 0.0),
            Vec4::new(-right.dot(eye), -up.dot(eye), forward.dot(eye), 1.0),
        ])
    }
    /// Depth from 0 at the near plane to 1 at the far one.
    pub fn perspective_rh(fov_y_radians: f32, aspect_ratio: f32, z_near: f32, z_far: f32) -> Self {
        let half_slope = (fov_y_radians / 2.0).tan();
        Self([
            Vec4::new(1.0 / (aspect_ratio * half_slope), 0.0, 0.0, 0.0),
            Vec4::new(0.0, 1.0 / half_slope, 0.0, 0.0),
            Vec4::new(0.0, 0.0, z_far / (z_near - z_far), -1.0),
            Vec4::new(0.0, 0.0, -(z_far * z_near) / (z_far - z_near), 0.0),
        ])
    }
    /// Depth from 0 at the near plane to 1 at the far one.
    pub fn orthographic_rh(
        left: f32,
        right: f32,
        bottom: f32,
        top: f32,
        near: f32,
        far: f32,
    ) -> Self {
        Self([
            Vec4::new(2.0 / (right - left), 0.0, 0.0, 0.0),
            Vec4::new(0.0, 2.0 / (top - bottom), 0.0, 0.0),
            Vec4::new(0.0, 0.0, -1.0 / (far - near), 0.0),
            Vec4::new(
                -(right + left) / (right - left),
                -(top + bottom) / (top - bottom),
                -near / (far - near),
                1.0,
            ),
        ])
    }
    pub fn transform_point3(&self, point: Vec3) -> Vec3 {
        (*self * point.extend(1.0)).xyz()
    }
    pub fn transform_vector3(&self, direction: Vec3) -> Vec3 {
        (*self * direction.extend(0.0)).xyz()
    }
    pub fn determinant(&self) -> f32 {
        let m = &self.0;
        let s00 = m[2].z * m[3].w - m[3].z * m[2].w;
        let s01 = m[2].y * m[3].w - m[3].y * m[2].w;
        let s02 = m[2].y * m[3].z - m[3].y * m[2].z;
        let s03 = m[2].x * m[3].w - m[3].x * m[2].w;
        let s04 = m[2].x * m[3].z - m[3].x * m[2].z;
        let s05 = m[2].x * m[3].y - m[3].x * m[2].y;
        m[0].x * (m[1].y * s00 - m[1].z * s01 + m[1].w * s02)
            + m[0].y * -(m[1].x * s00 - m[1].z * s03 + m[1].w * s04)
            + m[0].z * (m[1].x * s01 - m[1].y * s03 + m[1].w * s05)
            + m[0].w * -(m[1].x * s02 - m[1].y * s04 + m[1].z * s05)
    }
    #[must_use]
    pub fn inverse(&self) -> Self {
        let m = &self.0;
        // The 2x2 determinant of two rows of two columns.
        let sub = |a: usize, b: usize, row: usize, below: usize| {
            m[a][row] * m[b][below] - m[b][row] * m[a][below]
        };
        let fac = |row, below| {
            let first = sub(2, 3, row, below);
            Vec4::new(first, first, sub(1, 3, row, below), sub(1, 2, row, below))
        };
        let (fac0, fac1, fac2) = (fac(2, 3), fac(1, 3), fac(1, 2));
        let (fac3, fac4, fac5) = (fac(0, 3), fac(0, 2), fac(0, 1));
        let row = |r: usize| Vec4::new(m[1][r], m[0][r], m[0][r], m[0][r]);
        let (v0, v1, v2, v3) = (row(0), row(1), row(2), row(3));
        let sign_a = Vec4::new(1.0, -1.0, 1.0, -1.0);
        let sign_b = Vec4::new(-1.0, 1.0, -1.0, 1.0);
        let inverse = [
            (v1 * fac0 - v2 * fac1 + v3 * fac2) * sign_a,
            (v0 * fac0 - v2 * fac3 + v3 * fac4) * sign_b,
            (v0 * fac1 - v1 * fac3 + v3 * fac5) * sign_a,
            (v0 * fac2 - v1 * fac4 + v2 * fac5) * sign_b,
        ];
        let first_row = Vec4::new(inverse[0].x, inverse[1].x, inverse[2].x, inverse[3].x);
        let one_over = 1.0 / m[0].dot(first_row);
        Self(inverse.map(|column| column * one_over))
    }
}
impl Mul<Vec4> for Mat4 {
    type Output = Vec4;
    fn mul(self, v: Vec4) -> Vec4 {
        (self.0[0] * v.x + self.0[1] * v.y) + (self.0[2] * v.z + self.0[3] * v.w)
    }
}
impl Mul for Mat4 {
    type Output = Self;
    fn mul(self, o: Self) -> Self {
        Self(o.0.map(|c| self.0[0] * c.x + self.0[1] * c.y + self.0[2] * c.z + self.0[3] * c.w))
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

/// The mix of both, exactly `a` at 0 and `b` at 1 (as `std::lerp` of C++).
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
        let mut axis = Vec3::RIGHT.cross(from_unit);
        if axis.dot(axis) < 1e-6 {
            axis = Vec3::UP.cross(from_unit);
        }
        axis = axis.normalize();
        return Quat::from_xyzw(axis.x, axis.y, axis.z, 0.0);
    }
    let axis = from_unit.cross(to_unit);
    Quat::from_xyzw(axis.x, axis.y, axis.z, 1.0 + cos_angle).normalize()
}

pub fn slerp_shortest(a: Quat, b: Quat, alpha: f32) -> Quat {
    let clamped = alpha.clamp(0.0, 1.0);
    let safe_b = if a.dot(b) < 0.0 { -b } else { b };
    a.slerp(safe_b, clamped).normalize()
}

pub fn rotation_facing(forward: Vec3) -> Quat {
    let length_squared = forward.dot(forward);
    if !length_squared.is_finite() || length_squared <= 1e-12 {
        return Quat::IDENTITY;
    }
    let back = -forward / length_squared.sqrt();
    let up_hint = if back.y.abs() > 0.9999 {
        Vec3::FORWARD
    } else {
        Vec3::UP
    };
    let right = up_hint.cross(back).normalize();
    let up = back.cross(right);
    Mat3([right, up, back]).to_quat().normalize()
}

pub fn extract_rotation(matrix: &Mat4) -> Quat {
    let columns = Mat3::from_mat4(matrix).0;
    let [sx, sy, sz] = columns.map(Vec3::length);
    if sx <= 1e-6 || sy <= 1e-6 || sz <= 1e-6 {
        return Quat::IDENTITY;
    }
    let mut rotation = Mat3([columns[0] / sx, columns[1] / sy, columns[2] / sz]);
    if rotation.determinant() < 0.0 {
        rotation.0[0] = -rotation.0[0];
    }
    rotation.to_quat().normalize()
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
