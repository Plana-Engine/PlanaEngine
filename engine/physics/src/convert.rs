//! Between the engine's numbers and Rapier's.

use plana_core::math::{Quat, Vec3, WorldPosition, normalize_or_identity};
use rapier3d_f64::prelude::{Pose, Rotation, Vector};

pub(crate) fn point(position: WorldPosition) -> Vector {
    Vector::new(position.x, position.y, position.z)
}
pub(crate) fn position_of(point: Vector) -> WorldPosition {
    WorldPosition::new(point.x, point.y, point.z)
}
/// Zero for a vector that is not finite.
pub(crate) fn vector(value: Vec3) -> Vector {
    if value.is_finite() {
        value.as_dvec3()
    } else {
        Vector::ZERO
    }
}
pub(crate) fn rotation(value: Quat) -> Rotation {
    normalize_or_identity(value).as_dquat().normalize()
}
pub(crate) fn quat_of(rotation: &Rotation) -> Quat {
    normalize_or_identity(rotation.as_quat())
}
pub(crate) fn pose(position: WorldPosition, turn: Quat) -> Pose {
    Pose::from_parts(point(position), rotation(turn))
}
