use std::ops::{Add, Div, Mul, Neg, Sub};

macro_rules! angle {
    ($name:ident) => {
        #[derive(Clone, Copy, Debug, Default, PartialEq, PartialOrd)]
        pub struct $name(pub f32);

        impl Add for $name {
            type Output = Self;
            fn add(self, other: Self) -> Self {
                Self(self.0 + other.0)
            }
        }
        impl Sub for $name {
            type Output = Self;
            fn sub(self, other: Self) -> Self {
                Self(self.0 - other.0)
            }
        }
        impl Neg for $name {
            type Output = Self;
            fn neg(self) -> Self {
                Self(-self.0)
            }
        }
        impl Mul<f32> for $name {
            type Output = Self;
            fn mul(self, factor: f32) -> Self {
                Self(self.0 * factor)
            }
        }
        impl Div<f32> for $name {
            type Output = Self;
            fn div(self, divisor: f32) -> Self {
                Self(self.0 / divisor)
            }
        }
    };
}
angle!(Degrees);
angle!(Radians);

impl From<Degrees> for Radians {
    fn from(angle: Degrees) -> Self {
        Self(angle.0 * 0.017_453_292)
    }
}
impl From<Radians> for Degrees {
    fn from(angle: Radians) -> Self {
        Self(angle.0 * 57.295_78)
    }
}
