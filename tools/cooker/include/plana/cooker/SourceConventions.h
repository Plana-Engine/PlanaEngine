#pragma once

// Every axis, handedness and unit conversion from a foreign source format into the engine frame (right-handed,
// +Y up, meters, characters face +Z; AGENTS.md rule `axis-convention`) lives here, and nowhere else in the cooker
// (AGENTS.md rule `source-conventions`, checked by cmake/CheckArchitecture.cmake). Known-answer tests:
// tests/cooker/TestSourceConventions.cpp.
//
// | Source                          | Handedness | Forward | Unit    | Conversion here                         |
// |---------------------------------|------------|---------|---------|-----------------------------------------|
// | MMD (PMX model, VMD motion)     | left       | -Z      | 0.08 m  | mirror Z: MmdPositionToEngine, ...      |
// | Unity (VRM 0.x secondaryAnim.)  | left       | +Z      | meters  | mirror Z: UnityVectorToGltf             |
// | glTF facing -Z (VRM 0.x, Mixamo)| right      | -Z      | meters  | turn 180 deg about Y: TurnToPositiveZ   |
// | glTF / VRM 1.0                  | right      | +Z      | meters  | none                                    |
//
// PMX models reach the cooker as glTF through scripts/convert_pmx_to_gltf.py, which applies the same MMD mirror
// (`to_gltf_vector`, `mirror_quaternion`); its known answers are in tests/scripts/test_pmx_converter.py
// (SourceConventionTest). The runtime half, camera orbit Euler angles to a rotation (Ry * Rx * Rz), is
// CameraOrbitRotation in engine/runtime/src/RuntimeTimeline.cpp.

#include <array>

#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::cooker::conventions {

// ---- MMD: left-handed, +Y up, models face -Z, one unit is 8 cm. Mirroring Z turns it into the engine frame and
// makes the model face +Z.

inline constexpr f32 MmdUnitToMeters = 0.08f;

// A point or offset: (x, y, -z), scaled to meters.
[[nodiscard]] inline core::Vec3 MmdPositionToEngine(const std::array<f32, 3>& MmdUnits) noexcept {
    return core::Vec3{MmdUnits[0] * MmdUnitToMeters, MmdUnits[1] * MmdUnitToMeters, -MmdUnits[2] * MmdUnitToMeters};
}

// A rotation: mirroring Z negates the X and Y parts of the quaternion.
[[nodiscard]] inline core::Quat MmdRotationToEngine(const core::Quat& MmdRotation) noexcept {
    return core::Quat{MmdRotation.w, -MmdRotation.x, -MmdRotation.y, MmdRotation.z};
}

// VMD light keys store the direction the light travels; the engine's sun_direction points at the sun. Mirroring Z
// and reversing gives (-x, -y, z), not yet normalized.
[[nodiscard]] inline core::Vec3 MmdLightTravelToSunDirection(const std::array<f32, 3>& Travel) noexcept {
    return core::Vec3{-Travel[0], -Travel[1], Travel[2]};
}

// A VMD camera key as the engine's CameraOrbit channel: target (meters), orbit Euler angles (radians), distance
// (meters along the orbit frame's +Z). MMD's camera sits at target + C * (0, 0, distance) (distance is negative in
// front of the model). Unlike bone and rigid body angles, VMD camera angles are the view's rotation: the camera
// itself turns by C = Ry(-y) * Rx(-x) * Rz(-z), so a negative X angle looks down from above (as saba and
// three.js's MMDLoader read it). Mirroring Z then negates C's X and Y angles: the engine's camera sits at
// target + Ry(y) * Rx(x) * Rz(-z) * (0, 0, D) with D = -distance (runtime: CameraOrbitRotation in
// RuntimeTimeline.cpp).
struct EngineCameraOrbit {
    std::array<f32, 3> TargetM{};
    std::array<f32, 3> OrbitAnglesRad{};
    f32 DistanceM = 0.0f;
};

[[nodiscard]] inline EngineCameraOrbit MmdCameraToEngine(
    const std::array<f32, 3>& TargetMmdUnits,
    const std::array<f32, 3>& ViewAnglesRad,
    f32 DistanceMmdUnits
) noexcept {
    return EngineCameraOrbit{
        .TargetM =
            {TargetMmdUnits[0] * MmdUnitToMeters,
             TargetMmdUnits[1] * MmdUnitToMeters,
             -TargetMmdUnits[2] * MmdUnitToMeters},
        .OrbitAnglesRad = {ViewAnglesRad[0], ViewAnglesRad[1], -ViewAnglesRad[2]},
        .DistanceM = -DistanceMmdUnits * MmdUnitToMeters,
    };
}

// ---- Unity (VRM 0.x `secondaryAnimation` collider offsets and gravity directions): left-handed, +Y up. Mirroring
// Z gives glTF's right-handed frame; the result is then in the same frame as the rest of the glTF file.

[[nodiscard]] inline f32 CanonicalZero(f32 Value) noexcept {
    return (Value == 0.0f) ? 0.0f : Value;  // -0.0 -> 0.0, so cooked files do not depend on the sign of zero.
}

[[nodiscard]] inline core::Vec3 UnityVectorToGltf(const core::Vec3& Unity) noexcept {
    return core::Vec3{Unity.x, Unity.y, CanonicalZero(-Unity.z)};
}

// ---- glTF models that face -Z (VRM 0.x, some Mixamo exports): turning 180 degrees about +Y makes them face +Z.

[[nodiscard]] inline core::Vec3 TurnToPositiveZ(const core::Vec3& FacingNegativeZ) noexcept {
    return core::Vec3{CanonicalZero(-FacingNegativeZ.x), FacingNegativeZ.y, CanonicalZero(-FacingNegativeZ.z)};
}

// The same turn as a matrix, for bind matrices and node transforms.
[[nodiscard]] inline core::Mat4 TurnToPositiveZMatrix() noexcept {
    return core::Mat4{-1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, -1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
}

}  // namespace plana::cooker::conventions
