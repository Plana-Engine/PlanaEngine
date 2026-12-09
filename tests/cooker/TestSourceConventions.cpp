#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <numbers>

#include "plana/cooker/SourceConventions.h"
#include "plana/core/Math.h"

// Known answers for tools/cooker/include/plana/cooker/SourceConventions.h (AGENTS.md rule `source-conventions`).
// Each case states a fact about the source format in its own words and checks where it lands in the engine frame
// (right-handed, +Y up, meters, characters face core::Axis::Forward = -Z with +X as their right).

namespace {

using Catch::Approx;
using namespace plana;
namespace conventions = plana::cooker::conventions;

constexpr f32 Pi = std::numbers::pi_v<f32>;

[[nodiscard]] bool Near(const core::Vec3& A, const core::Vec3& B, f32 Tolerance = 1e-5f) {
    return glm::length(A - B) <= Tolerance;
}

// The engine half of the camera convention (RuntimeTimeline.cpp CameraOrbitRotation): Ry * Rx * Rz, with the camera
// DistanceM behind the orbit frame's forward.
[[nodiscard]] core::Vec3 EngineCameraPosition(const conventions::EngineCameraOrbit& Orbit) {
    const core::Quat Ry = glm::angleAxis(Orbit.OrbitAnglesRad[1], core::Vec3{0.0f, 1.0f, 0.0f});
    const core::Quat Rx = glm::angleAxis(Orbit.OrbitAnglesRad[0], core::Vec3{1.0f, 0.0f, 0.0f});
    const core::Quat Rz = glm::angleAxis(Orbit.OrbitAnglesRad[2], core::Vec3{0.0f, 0.0f, 1.0f});
    const core::Vec3 Target{Orbit.TargetM[0], Orbit.TargetM[1], Orbit.TargetM[2]};
    return Target + ((Ry * Rx * Rz) * (core::Axis::Forward * Orbit.DistanceM));
}

}  // namespace

TEST_CASE("MMD bone positions: 8 cm units, mirrored Z into the model's glTF frame", "[cooker][conventions]") {
    CHECK(Near(conventions::MmdPositionToGltf({1.0f, 2.0f, 3.0f}), core::Vec3{0.08f, 0.16f, -0.24f}));
    // An MMD model faces -Z: its nose is at negative Z. A converted PMX model faces glTF +Z like every glTF model.
    const core::Vec3 Nose = conventions::MmdPositionToGltf({0.0f, 20.0f, -1.0f});
    CHECK(Nose.z > 0.0f);
    CHECK(Nose.y == Approx(1.6f));
}

TEST_CASE("MMD rotations: mirroring Z keeps rotate-then-mirror equal to mirror-then-rotate", "[cooker][conventions]") {
    const auto Mirror = [](const core::Vec3& V) {
        return core::Vec3{V.x, V.y, -V.z};
    };
    const std::array<core::Quat, 4> MmdTurns{
        glm::angleAxis(0.7f, core::Vec3{1.0f, 0.0f, 0.0f}),
        glm::angleAxis(-1.2f, core::Vec3{0.0f, 1.0f, 0.0f}),
        glm::angleAxis(0.4f, core::Vec3{0.0f, 0.0f, 1.0f}),
        glm::angleAxis(2.1f, glm::normalize(core::Vec3{0.3f, -0.8f, 0.5f})),
    };
    const core::Vec3 Probe{0.2f, -0.5f, 0.9f};
    for (const core::Quat& MmdTurn : MmdTurns) {
        const core::Quat GltfTurn = conventions::MmdRotationToGltf(MmdTurn);
        CHECK(Near(GltfTurn * Mirror(Probe), Mirror(MmdTurn * Probe)));
    }
    // 45 degrees about MMD +Y is 45 degrees about glTF -Y (same answer as TestVmdCooker).
    const core::Quat Gltf45 = conventions::MmdRotationToGltf(glm::angleAxis(Pi / 4.0f, core::Vec3{0.0f, 1.0f, 0.0f}));
    CHECK(Gltf45.y == Approx(-std::sin(Pi / 8.0f)));
    CHECK(Gltf45.w == Approx(std::cos(Pi / 8.0f)));
}

TEST_CASE(
    "VMD camera: distance -45 puts the camera in front, a negative X view angle looks down",
    "[cooker][conventions]"
) {
    // Distance is negative in front of the model: -45 MMD units is 3.6 m in front. The MMD stage faces -Z like the
    // engine, so the camera lands on engine -Z, in front of a character at the origin.
    const conventions::EngineCameraOrbit Front =
        conventions::MmdCameraToEngine({0.0f, 10.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, -45.0f);
    CHECK(Front.DistanceM == Approx(3.6f));
    const core::Vec3 FrontPosition = EngineCameraPosition(Front);
    CHECK(FrontPosition.z == Approx(-3.6f));
    CHECK(FrontPosition.y == Approx(0.8f));

    // A negative X view angle tilts the view down, so the camera rises above the target.
    const conventions::EngineCameraOrbit Down =
        conventions::MmdCameraToEngine({0.0f, 10.0f, 0.0f}, {-0.5f, 0.0f, 0.0f}, -45.0f);
    const core::Vec3 DownPosition = EngineCameraPosition(Down);
    CHECK(DownPosition.y > 0.8f + 1.0f);
    CHECK(DownPosition.z < 0.0f);

    // Mirroring X: pitch flips, yaw and roll keep their sign, and the target's X flips.
    const conventions::EngineCameraOrbit Turned =
        conventions::MmdCameraToEngine({1.0f, 2.0f, 3.0f}, {0.1f, 0.2f, 0.3f}, -10.0f);
    CHECK(Turned.OrbitAnglesRad[0] == -0.1f);
    CHECK(Turned.OrbitAnglesRad[1] == 0.2f);
    CHECK(Turned.OrbitAnglesRad[2] == 0.3f);
    CHECK(Near(core::Vec3{Turned.TargetM[0], Turned.TargetM[1], Turned.TargetM[2]}, core::Vec3{-0.08f, 0.16f, 0.24f}));
}

TEST_CASE(
    "VMD light: the stored direction is where light travels; the light entity faces it",
    "[cooker][conventions]"
) {
    // Light travelling (-0.5, -1, 0.5) in MMD travels (0.5, -1, 0.5) once X is mirrored: the light entity's forward.
    const core::Quat Rotation = conventions::MmdLightTravelToLightRotation({-0.5f, -1.0f, 0.5f});
    CHECK(Near(Rotation * core::Axis::Forward, glm::normalize(core::Vec3{0.5f, -1.0f, 0.5f})));
    // No roll: the light's right stays level.
    CHECK(std::abs((Rotation * core::Axis::Right).y) < 1e-6f);
    // A zero-length key shines straight down.
    CHECK(Near(conventions::MmdLightTravelToLightRotation({0.0f, 0.0f, 0.0f}) * core::Axis::Forward, -core::Axis::Up));
}

TEST_CASE("Unity (VRM 0.x) vectors mirror Z into glTF's right-handed frame", "[cooker][conventions]") {
    CHECK(Near(conventions::UnityVectorToGltf(core::Vec3{0.1f, 0.2f, 0.3f}), core::Vec3{0.1f, 0.2f, -0.3f}));
    // No negative zero in cooked data.
    CHECK(!std::signbit(conventions::UnityVectorToGltf(core::Vec3{0.0f, 0.0f, 0.0f}).z));
}

TEST_CASE("glTF models facing +Z turn 180 degrees about +Y to face the engine's forward", "[cooker][conventions]") {
    // A glTF character faces +Z, so its face is at positive Z and its left hand at +X. In the engine a character
    // faces -Z with +X as its right (AGENTS.md rule `axis-convention`), so its left hand is at -X.
    const core::Vec3 Face = conventions::TurnToEngineForward(core::Vec3{0.0f, 1.6f, 0.1f});
    CHECK(Near(Face, core::Vec3{0.0f, 1.6f, -0.1f}));
    CHECK(glm::dot(Face - core::Vec3{0.0f, 1.6f, 0.0f}, core::Axis::Forward) > 0.0f);
    const core::Vec3 LeftHand = conventions::TurnToEngineForward(core::Vec3{0.7f, 1.4f, 0.0f});
    CHECK(Near(LeftHand, core::Vec3{-0.7f, 1.4f, 0.0f}));
    CHECK(!std::signbit(conventions::TurnToEngineForward(core::Vec3{0.0f, 1.0f, 0.0f}).z));
    // The rotation and matrix forms do the same thing.
    const core::Vec3 Point{0.3f, 1.0f, -0.1f};
    CHECK(Near(
        conventions::TurnToEngineForward(core::Quat{1.0f, 0.0f, 0.0f, 0.0f}) * Point,
        conventions::TurnToEngineForward(Point)
    ));
    const core::Vec4 ViaMatrix = conventions::TurnToEngineForwardMatrix() * core::Vec4{Point, 1.0f};
    CHECK(Near(core::Vec3{ViaMatrix}, conventions::TurnToEngineForward(Point)));
}
