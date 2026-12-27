//! Where the axes of other formats become the engine's: +Y up, models face -Z.

use plana_core::math::{Mat4, Quat, Vec3, Vec4, rotation_facing, safe_normalize};

pub const MMD_UNIT_TO_METERS: f32 = 0.08;

/// Cooked files do not depend on the sign of zero.
pub fn canonical_zero(value: f32) -> f32 {
    if value == 0.0 { 0.0 } else { value }
}

/// A point or offset in the glTF frame of a converted PMX model: mirrored in Z and scaled to meters.
pub fn mmd_position_to_gltf(mmd_units: [f32; 3]) -> Vec3 {
    let [x, y, z] = mmd_units;
    Vec3::new(
        x * MMD_UNIT_TO_METERS,
        y * MMD_UNIT_TO_METERS,
        -z * MMD_UNIT_TO_METERS,
    )
}

pub fn mmd_rotation_to_gltf(rotation: Quat) -> Quat {
    Quat::from_xyzw(-rotation.x, -rotation.y, rotation.z, rotation.w)
}

/// World data (camera, light) goes straight to the engine frame by mirroring X: the MMD stage keeps facing -Z.
pub fn mmd_light_travel_to_rotation(travel: [f32; 3]) -> Quat {
    let engine_travel = Vec3::new(
        canonical_zero(-travel[0]),
        canonical_zero(travel[1]),
        canonical_zero(travel[2]),
    );
    rotation_facing(safe_normalize(engine_travel, Vec3::NEG_Y))
}

pub struct CameraOrbit {
    pub target_m: [f32; 3],
    pub orbit_angles_rad: [f32; 3],
    pub distance_m: f32,
}

/// MMD's camera angles turn the view itself: a negative X angle looks down from above.
pub fn mmd_camera_to_engine(
    target_units: [f32; 3],
    view_angles_rad: [f32; 3],
    distance_units: f32,
) -> CameraOrbit {
    CameraOrbit {
        target_m: [
            canonical_zero(-target_units[0] * MMD_UNIT_TO_METERS),
            target_units[1] * MMD_UNIT_TO_METERS,
            target_units[2] * MMD_UNIT_TO_METERS,
        ],
        orbit_angles_rad: [
            canonical_zero(-view_angles_rad[0]),
            view_angles_rad[1],
            view_angles_rad[2],
        ],
        distance_m: -distance_units * MMD_UNIT_TO_METERS,
    }
}

/// Unity (VRM 0.x) is left-handed: mirroring Z gives glTF's frame.
pub fn unity_vector_to_gltf(unity: Vec3) -> Vec3 {
    Vec3::new(unity.x, unity.y, canonical_zero(-unity.z))
}

/// glTF models face +Z; half a turn about +Y makes them face the engine's forward.
pub fn turn_to_engine_forward(facing_positive_z: Vec3) -> Vec3 {
    let v = facing_positive_z;
    Vec3::new(canonical_zero(-v.x), v.y, canonical_zero(-v.z))
}

pub fn turn_rotation_to_engine_forward(facing_positive_z: Quat) -> Quat {
    Quat::from_axis_angle(Vec3::Y, std::f32::consts::PI) * facing_positive_z
}

pub const TURN_TO_ENGINE_FORWARD: Mat4 = Mat4::from_cols(
    Vec4::new(-1.0, 0.0, 0.0, 0.0),
    Vec4::new(0.0, 1.0, 0.0, 0.0),
    Vec4::new(0.0, 0.0, -1.0, 0.0),
    Vec4::new(0.0, 0.0, 0.0, 1.0),
);
