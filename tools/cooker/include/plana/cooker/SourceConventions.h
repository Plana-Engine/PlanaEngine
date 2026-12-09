#pragma once

// Every axis, handedness and unit conversion from a foreign source format into the engine frame (right-handed,
// +Y up, meters, every model faces core::Axis::Forward = -Z with +X as its right; AGENTS.md rule `axis-convention`)
// lives here, and nowhere else in the cooker (AGENTS.md rule `source-conventions`, checked by
// cmake/CheckArchitecture.cmake). Known-answer tests: tests/cooker/TestSourceConventions.cpp.
//
// | Source                          | Handedness | Forward | Unit    | Conversion here                             |
// |---------------------------------|------------|---------|---------|---------------------------------------------|
// | glTF / VRM 1.0                  | right      | +Z      | meters  | turn 180 deg about +Y: TurnToEngineForward  |
// | glTF facing -Z (VRM 0.x, Mixamo)| right      | -Z      | meters  | none                                        |
// | MMD bone motion (VMD)           | left       | -Z      | 0.08 m  | mirror Z into the model's glTF frame:       |
// |                                 |            |         |         | MmdPositionToGltf, MmdRotationToGltf; the   |
// |                                 |            |         |         | glTF turn then applies to root joints       |
// | MMD world data (VMD camera/light)| left      | -Z      | 0.08 m  | mirror X: MmdCameraToEngine, ...            |
// | Unity (VRM 0.x secondaryAnim.)  | left       | +Z      | meters  | mirror Z: UnityVectorToGltf                 |
//
// PMX models reach the cooker as glTF through scripts/convert_pmx_to_gltf.py, which applies the same MMD mirror
// (`to_gltf_vector`, `mirror_quaternion`) and so faces glTF +Z; its known answers are in
// tests/scripts/test_pmx_converter.py (SourceConventionTest). The runtime half, camera orbit Euler angles to a
// rotation (Ry * Rx * Rz), is CameraOrbitRotation in engine/runtime/src/RuntimeTimeline.cpp.

#include <array>
#include <numbers>

#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::cooker::conventions {

// ---- MMD: left-handed, +Y up, models face -Z, one unit is 8 cm.

inline constexpr f32 MmdUnitToMeters = 0.08f;

[[nodiscard]] inline f32 CanonicalZero(f32 Value) noexcept {
    return (Value == 0.0f) ? 0.0f : Value;  // -0.0 -> 0.0, so cooked files do not depend on the sign of zero.
}

// Bone motion: a point or offset in the glTF frame of a converted PMX model, (x, y, -z) scaled to meters (the same
// mirror as scripts/convert_pmx_to_gltf.py). The model then faces glTF +Z.
[[nodiscard]] inline core::Vec3 MmdPositionToGltf(const std::array<f32, 3>& MmdUnits) noexcept {
    return core::Vec3{MmdUnits[0] * MmdUnitToMeters, MmdUnits[1] * MmdUnitToMeters, -MmdUnits[2] * MmdUnitToMeters};
}

// A bone rotation: mirroring Z negates the X and Y parts of the quaternion.
[[nodiscard]] inline core::Quat MmdRotationToGltf(const core::Quat& MmdRotation) noexcept {
    return core::Quat{MmdRotation.w, -MmdRotation.x, -MmdRotation.y, MmdRotation.z};
}

// World data (camera, light) goes straight to the engine frame by mirroring X: the MMD stage keeps facing -Z.

// VMD light keys store the direction the light travels; an engine DirectionalLight shines along its entity's forward.
// Mirroring X gives the travel (-x, y, z), and the light entity's rotation turns Axis::Forward onto it (a light shining
// straight down for a zero-length key).
[[nodiscard]] inline core::Quat MmdLightTravelToLightRotation(const std::array<f32, 3>& Travel) noexcept {
    const core::Vec3 EngineTravel{CanonicalZero(-Travel[0]), CanonicalZero(Travel[1]), CanonicalZero(Travel[2])};
    return core::RotationFacing(core::SafeNormalize(EngineTravel, -core::Axis::Up));
}

// A VMD camera key as the engine's CameraOrbit channel: target (meters), orbit Euler angles (radians), distance
// (meters along the orbit frame's forward, core::Axis::Forward). MMD's camera sits at target + C * (0, 0, distance)
// (distance is negative in front of the model). Unlike bone and rigid body angles, VMD camera angles are the view's
// rotation: the camera itself turns by C = Ry(-y) * Rx(-x) * Rz(-z), so a negative X angle looks down from above
// (as saba and three.js's MMDLoader read it). Mirroring X negates C's Y and Z angles: the engine's camera sits at
// target + Ry(y) * Rx(-x) * Rz(z) * (0, 0, -D) with D = -distance (runtime: CameraOrbitRotation in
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
            {CanonicalZero(-TargetMmdUnits[0] * MmdUnitToMeters),
             TargetMmdUnits[1] * MmdUnitToMeters,
             TargetMmdUnits[2] * MmdUnitToMeters},
        .OrbitAnglesRad = {CanonicalZero(-ViewAnglesRad[0]), ViewAnglesRad[1], ViewAnglesRad[2]},
        .DistanceM = -DistanceMmdUnits * MmdUnitToMeters,
    };
}

// ---- Unity (VRM 0.x `secondaryAnimation` collider offsets and gravity directions): left-handed, +Y up. Mirroring
// Z gives glTF's right-handed frame; the result is then in the same frame as the rest of the glTF file.

[[nodiscard]] inline core::Vec3 UnityVectorToGltf(const core::Vec3& Unity) noexcept {
    return core::Vec3{Unity.x, Unity.y, CanonicalZero(-Unity.z)};
}

// ---- glTF models face +Z (glTF 2.0, VRM 1.0): turning 180 degrees about +Y makes them face the engine's forward
// (-Z). The turn goes into vertices, the root joints' bind pose and animation, and model-space directions.

[[nodiscard]] inline core::Vec3 TurnToEngineForward(const core::Vec3& FacingPositiveZ) noexcept {
    return core::Vec3{CanonicalZero(-FacingPositiveZ.x), FacingPositiveZ.y, CanonicalZero(-FacingPositiveZ.z)};
}

// The same turn as a rotation, applied before a root joint's own rotation.
[[nodiscard]] inline core::Quat TurnToEngineForward(const core::Quat& FacingPositiveZ) noexcept {
    return glm::angleAxis(std::numbers::pi_v<f32>, core::Vec3{0.0f, 1.0f, 0.0f}) * FacingPositiveZ;
}

// The same turn as a matrix, for bind matrices and node transforms.
[[nodiscard]] inline core::Mat4 TurnToEngineForwardMatrix() noexcept {
    return core::Mat4{-1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, -1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
}

}  // namespace plana::cooker::conventions
