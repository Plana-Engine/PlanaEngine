use std::ops::{Add, Div, Mul, Neg, Sub};

use glam::FloatExt;

macro_rules! angle {
    ($name:ident, $full_turn:expr) => {
        #[derive(Clone, Copy, Debug, Default, PartialEq, PartialOrd)]
        pub struct $name(pub f32);

        impl $name {
            /// The same direction, at most half a turn either way.
            #[must_use]
            pub fn wrap_signed(self) -> Self {
                let within_a_turn = self.0 % $full_turn;
                Self(if within_a_turn > $full_turn / 2.0 {
                    within_a_turn - $full_turn
                } else if within_a_turn < -$full_turn / 2.0 {
                    within_a_turn + $full_turn
                } else {
                    within_a_turn
                })
            }

            /// `self` at 0, `to` at 1; it does not look for the short way around.
            #[must_use]
            pub fn lerp(self, to: Self, alpha: f32) -> Self {
                Self(self.0.lerp(to.0, alpha))
            }
        }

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
angle!(Degrees, 360.0);
angle!(Radians, std::f32::consts::TAU);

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
