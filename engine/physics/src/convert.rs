//! Between the engine's numbers and Rapier's.

use plana_core::math::{DVec3, Quat, Vec3, WorldPosition, safe_normalize_quat};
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
        Vector::new(value.x.into(), value.y.into(), value.z.into())
    } else {
        Vector::ZERO
    }
}
pub(crate) fn vec3_of(vector: Vector) -> Vec3 {
    DVec3::new(vector.x, vector.y, vector.z).as_vec3()
}
pub(crate) fn rotation(value: Quat) -> Rotation {
    let value = safe_normalize_quat(value);
    Rotation::from_xyzw(
        value.x.into(),
        value.y.into(),
        value.z.into(),
        value.w.into(),
    )
    .normalize()
}
pub(crate) fn quat_of(rotation: &Rotation) -> Quat {
    safe_normalize_quat(Quat::from_xyzw(
        rotation.x as f32,
        rotation.y as f32,
        rotation.z as f32,
        rotation.w as f32,
    ))
}
pub(crate) fn pose(position: WorldPosition, turn: Quat) -> Pose {
    Pose::from_parts(point(position), rotation(turn))
}
