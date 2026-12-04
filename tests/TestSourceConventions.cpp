#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <numbers>

#include "plana/cooker/SourceConventions.h"
#include "plana/core/Math.h"

// Known answers for tools/cooker/include/plana/cooker/SourceConventions.h (AGENTS.md rule `source-conventions`).
// Each case states a fact about the source format in its own words and checks where it lands in the engine frame
// (right-handed, +Y up, meters, characters face +Z).

namespace {

using Catch::Approx;
using namespace plana;
namespace conventions = plana::cooker::conventions;

constexpr f32 Pi = std::numbers::pi_v<f32>;

[[nodiscard]] bool Near(const core::Vec3& A, const core::Vec3& B, f32 Tolerance = 1e-5f) {
    return glm::length(A - B) <= Tolerance;
}

// The engine half of the camera convention (RuntimeTimeline.cpp CameraOrbitRotation): Ry * Rx * Rz.
[[nodiscard]] core::Vec3 EngineCameraPosition(const conventions::EngineCameraOrbit& Orbit) {
    const core::Quat Ry = glm::angleAxis(Orbit.OrbitAnglesRad[1], core::Vec3{0.0f, 1.0f, 0.0f});
    const core::Quat Rx = glm::angleAxis(Orbit.OrbitAnglesRad[0], core::Vec3{1.0f, 0.0f, 0.0f});
    const core::Quat Rz = glm::angleAxis(Orbit.OrbitAnglesRad[2], core::Vec3{0.0f, 0.0f, 1.0f});
    const core::Vec3 Target{Orbit.TargetM[0], Orbit.TargetM[1], Orbit.TargetM[2]};
    return Target + ((Ry * Rx * Rz) * core::Vec3{0.0f, 0.0f, Orbit.DistanceM});
}

}  // namespace

TEST_CASE("MMD positions: 8 cm units, model front on -Z becomes engine +Z", "[cooker][conventions]") {
    CHECK(Near(conventions::MmdPositionToEngine({1.0f, 2.0f, 3.0f}), core::Vec3{0.08f, 0.16f, -0.24f}));
    // An MMD model faces -Z: its nose is at negative Z. In the engine characters face +Z.
    const core::Vec3 Nose = conventions::MmdPositionToEngine({0.0f, 20.0f, -1.0f});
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
        const core::Quat EngineTurn = conventions::MmdRotationToEngine(MmdTurn);
        CHECK(Near(EngineTurn * Mirror(Probe), Mirror(MmdTurn * Probe)));
    }
    // 45 degrees about MMD +Y is 45 degrees about engine -Y (same answer as TestVmdCooker).
    const core::Quat Engine45 =
        conventions::MmdRotationToEngine(glm::angleAxis(Pi / 4.0f, core::Vec3{0.0f, 1.0f, 0.0f}));
    CHECK(Engine45.y == Approx(-std::sin(Pi / 8.0f)));
    CHECK(Engine45.w == Approx(std::cos(Pi / 8.0f)));
}

TEST_CASE(
    "VMD camera: distance -45 puts the camera in front, a negative X view angle looks down",
    "[cooker][conventions]"
) {
    // Distance is negative in front of the model: -45 MMD units is 3.6 m in front, on engine +Z.
    const conventions::EngineCameraOrbit Front =
        conventions::MmdCameraToEngine({0.0f, 10.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, -45.0f);
    CHECK(Front.DistanceM == Approx(3.6f));
    const core::Vec3 FrontPosition = EngineCameraPosition(Front);
    CHECK(FrontPosition.z == Approx(3.6f));
    CHECK(FrontPosition.y == Approx(0.8f));

    // A negative X view angle tilts the view down, so the camera rises above the target (PR #175).
    const conventions::EngineCameraOrbit Down =
        conventions::MmdCameraToEngine({0.0f, 10.0f, 0.0f}, {-0.5f, 0.0f, 0.0f}, -45.0f);
    const core::Vec3 DownPosition = EngineCameraPosition(Down);
    CHECK(DownPosition.y > 0.8f + 1.0f);
    CHECK(DownPosition.z > 0.0f);

    // Yaw keeps its sign through the mirror and roll flips (same answer as TestVmdCooker).
    const conventions::EngineCameraOrbit Turned = conventions::MmdCameraToEngine({}, {0.1f, 0.2f, 0.3f}, -10.0f);
    CHECK(Turned.OrbitAnglesRad[0] == 0.1f);
    CHECK(Turned.OrbitAnglesRad[1] == 0.2f);
    CHECK(Turned.OrbitAnglesRad[2] == -0.3f);
}

TEST_CASE("VMD light: the stored direction is where light travels; the sun is the other way", "[cooker][conventions]") {
    // Light travelling (-0.5, -1, 0.5) comes from a sun at (0.5, 1, -0.5) in MMD; mirroring Z gives (0.5, 1, 0.5).
    const core::Vec3 Sun = conventions::MmdLightTravelToSunDirection({-0.5f, -1.0f, 0.5f});
    CHECK(Near(Sun, core::Vec3{0.5f, 1.0f, 0.5f}));
}

TEST_CASE("Unity (VRM 0.x) vectors mirror Z into glTF's right-handed frame", "[cooker][conventions]") {
    CHECK(Near(conventions::UnityVectorToGltf(core::Vec3{0.1f, 0.2f, 0.3f}), core::Vec3{0.1f, 0.2f, -0.3f}));
    // No negative zero in cooked data.
    CHECK(!std::signbit(conventions::UnityVectorToGltf(core::Vec3{0.0f, 0.0f, 0.0f}).z));
}

TEST_CASE("glTF models facing -Z turn 180 degrees about +Y", "[cooker][conventions]") {
    // A VRM 0.x character faces -Z, so its face is at negative Z and its left hand at -X. In the engine a
    // character faces +Z with local -X as its right (AGENTS.md rule `axis-convention`), so its left hand is at +X.
    const core::Vec3 Face = conventions::TurnToPositiveZ(core::Vec3{0.0f, 1.6f, -0.1f});
    CHECK(Near(Face, core::Vec3{0.0f, 1.6f, 0.1f}));
    const core::Vec3 LeftHand = conventions::TurnToPositiveZ(core::Vec3{-0.7f, 1.4f, 0.0f});
    CHECK(Near(LeftHand, core::Vec3{0.7f, 1.4f, 0.0f}));
    // The matrix form does the same thing.
    const core::Vec4 ViaMatrix = conventions::TurnToPositiveZMatrix() * core::Vec4{0.3f, 1.0f, -0.1f, 1.0f};
    CHECK(Near(core::Vec3{ViaMatrix}, conventions::TurnToPositiveZ(core::Vec3{0.3f, 1.0f, -0.1f})));
}
