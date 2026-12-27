#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <numbers>

#include "plana/core/Math.h"

namespace {

using namespace plana;

constexpr f32 HalfPi = std::numbers::pi_v<f32> * 0.5f;

void CheckNear(const core::Vec3& Actual, const core::Vec3& Expected) {
    CHECK(Actual.x == Catch::Approx(Expected.x).margin(1e-6f));
    CHECK(Actual.y == Catch::Approx(Expected.y).margin(1e-6f));
    CHECK(Actual.z == Catch::Approx(Expected.z).margin(1e-6f));
}

}  // namespace

TEST_CASE("The engine faces -Z with +X on its right and +Y up, right-handed", "[core]") {
    CheckNear(core::Axis::Forward, core::Vec3{0.0f, 0.0f, -1.0f});
    CheckNear(core::Axis::Right, core::Vec3{1.0f, 0.0f, 0.0f});
    CheckNear(core::Axis::Up, core::Vec3{0.0f, 1.0f, 0.0f});
    CheckNear(glm::cross(core::Axis::Right, core::Axis::Up), -core::Axis::Forward);
    CheckNear(glm::cross(core::Axis::Forward, core::Axis::Up), core::Axis::Right);
}

TEST_CASE("Yaw 0 faces forward and a positive yaw turns left, like a rotation about up", "[core]") {
    CheckNear(core::YawForward(0.0f), core::Axis::Forward);
    CheckNear(core::YawRight(0.0f), core::Axis::Right);
    CheckNear(core::YawForward(HalfPi), -core::Axis::Right);
    CheckNear(core::YawRight(HalfPi), core::Axis::Forward);
    for (const f32 YawRad : {-2.5f, -0.4f, 0.3f, 1.2f, 3.0f}) {
        const core::Quat Turn = glm::angleAxis(YawRad, core::Axis::Up);
        CheckNear(core::YawForward(YawRad), Turn * core::Axis::Forward);
        CheckNear(core::YawRight(YawRad), Turn * core::Axis::Right);
        CHECK(core::YawRadOf(core::YawForward(YawRad) * 3.0f) == Catch::Approx(YawRad).margin(1e-5f));
        const core::Vec2 Xz = core::YawForwardXz(YawRad);
        CHECK(Xz.x == Catch::Approx(core::YawForward(YawRad).x).margin(1e-6f));
        CHECK(Xz.y == Catch::Approx(core::YawForward(YawRad).z).margin(1e-6f));
        CHECK(core::YawRadOfXz(Xz * 2.0f) == Catch::Approx(YawRad).margin(1e-5f));
    }
}

TEST_CASE("YawPitchForward is the forward of the same yaw and pitch as a Transform rotation", "[core]") {
    const f32 PitchRad = 0.35f;
    CHECK(core::YawPitchForward(0.0f, PitchRad).y > 0.0f);
    for (const core::Vec2 YawPitchDeg :
         {core::Vec2{0.0f, 20.0f}, core::Vec2{135.0f, -40.0f}, core::Vec2{-60.0f, 75.0f}}) {
        const core::Quat Rotation = core::QuatFromPitchYawRollDeg(core::Vec3{YawPitchDeg.y, YawPitchDeg.x, 0.0f});
        CheckNear(
            core::YawPitchForward(glm::radians(YawPitchDeg.x), glm::radians(YawPitchDeg.y)),
            Rotation * core::Axis::Forward
        );
    }
    CheckNear(core::YawPitchForward(HalfPi, 0.0f), core::YawForward(HalfPi));
}

TEST_CASE("RotationFacing turns forward onto a direction without roll", "[core]") {
    CheckNear(core::RotationFacing(core::Axis::Forward * 2.0f) * core::Axis::Up, core::Axis::Up);
    CheckNear(core::RotationFacing(core::YawForward(0.8f)) * core::Axis::Forward, core::YawForward(0.8f));
    for (const core::Vec3 Direction : {core::Vec3{0.3f, -0.8f, 0.5f}, core::Vec3{-0.55f, 0.8f, -0.65f}}) {
        const core::Quat Rotation = core::RotationFacing(Direction);
        CheckNear(Rotation * core::Axis::Forward, glm::normalize(Direction));
        CHECK((Rotation * core::Axis::Right).y == Catch::Approx(0.0f).margin(1e-6f));
        CHECK((Rotation * core::Axis::Up).y > 0.0f);
    }
    CheckNear(core::RotationFacing(-core::Axis::Up) * core::Axis::Forward, -core::Axis::Up);
    CheckNear(core::RotationFacing(core::Vec3{0.0f, 0.0f, 0.0f}) * core::Axis::Forward, core::Axis::Forward);
}
