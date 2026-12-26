#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <numbers>

#include "plana/core/GroundMotion.h"

namespace {

using namespace plana;

constexpr f32 TickSec = 1.0f / 60.0f;
constexpr core::Vec2 Ahead{0.0f, 1.0f};

core::GroundMoveLimits WalkerLimits() {
    return core::GroundMoveLimits{
        .AccelerationMps2 = 3.5f,
        .DecelerationMps2 = 2.0f,
        .TurnRateRadPerSec = std::numbers::pi_v<f32>,
        .TurnFrictionPerSec = 20.0f,
    };
}

f32 HeadingRad(core::Vec2 Velocity) {
    return std::atan2(Velocity.x, Velocity.y);
}

}  // namespace

TEST_CASE("A swung velocity keeps its speed and never turns faster than the body", "[core][character]") {
    const core::GroundMoveLimits Limits = WalkerLimits();
    core::Vec2 Velocity{0.0f, 1.5f};
    const core::Vec2 Desired{1.5f, 0.0f};
    f32 Heading = HeadingRad(Velocity);
    for (i32 Tick = 0; Tick < 40; ++Tick) {
        Velocity = core::StepGroundVelocity(Velocity, Desired, Ahead, true, Limits, TickSec);
        const f32 NextHeading = HeadingRad(Velocity);
        CHECK(std::abs(NextHeading - Heading) <= Limits.TurnRateRadPerSec * TickSec + 1e-5f);
        CHECK(glm::length(Velocity) == Catch::Approx(1.5f).margin(1e-4f));
        Heading = NextHeading;
    }
    CHECK(Heading == Catch::Approx(std::numbers::pi_v<f32> * 0.5f).margin(0.02f));
}

TEST_CASE(
    "Easing off to a slower pace and stopping use the deceleration, reversing the acceleration",
    "[core][character]"
) {
    const core::GroundMoveLimits Limits = WalkerLimits();
    const core::Vec2 Sprint{0.0f, 2.5f};
    CHECK(
        core::StepGroundVelocity(Sprint, core::Vec2{0.0f, 1.25f}, Ahead, true, Limits, TickSec).y ==
        Catch::Approx(2.5f - Limits.DecelerationMps2 * TickSec)
    );
    CHECK(
        core::StepGroundVelocity(Sprint, core::Vec2{0.0f, 0.0f}, Ahead, false, Limits, TickSec).y ==
        Catch::Approx(2.5f - Limits.DecelerationMps2 * TickSec)
    );
    const core::Vec2 Reversed = core::StepGroundVelocity(Sprint, core::Vec2{0.0f, -2.5f}, Ahead, true, Limits, TickSec);
    CHECK(Reversed.x == Catch::Approx(0.0f).margin(1e-6f));
    CHECK(Reversed.y == Catch::Approx(2.5f - Limits.AccelerationMps2 * TickSec));
    CHECK(
        core::StepGroundVelocity(core::Vec2{0.0f, 1.0f}, core::Vec2{0.0f, 2.5f}, Ahead, true, Limits, TickSec).y ==
        Catch::Approx(1.0f + Limits.AccelerationMps2 * TickSec)
    );
}

TEST_CASE("Without turn friction the acceleration alone bends the velocity", "[core][character]") {
    core::GroundMoveLimits Limits = WalkerLimits();
    Limits.TurnFrictionPerSec = 0.0f;
    const core::Vec2 Next =
        core::StepGroundVelocity(core::Vec2{0.0f, 1.5f}, core::Vec2{1.5f, 0.0f}, Ahead, true, Limits, TickSec);
    const f32 StepMps = Limits.AccelerationMps2 * TickSec;
    CHECK(Next.x == Catch::Approx(StepMps * std::numbers::sqrt2_v<f32> * 0.5f));
    CHECK(Next.y == Catch::Approx(1.5f - StepMps * std::numbers::sqrt2_v<f32> * 0.5f));
}

TEST_CASE("A time to full speed takes as long to walk as to run", "[core][character]") {
    core::GroundMoveLimits Limits = WalkerLimits();
    Limits.FullSpeedSec = 0.5f;
    for (const f32 SpeedMps : {1.25f, 3.2f}) {
        core::Vec2 Velocity{0.0f, 0.0f};
        for (i32 Tick = 0; Tick < 15; ++Tick) {
            Velocity = core::StepGroundVelocity(Velocity, Ahead * SpeedMps, Ahead, true, Limits, TickSec);
        }
        CHECK(glm::length(Velocity) == Catch::Approx(SpeedMps * 0.5f));
    }
}

TEST_CASE("Facing eases toward the target, never faster than the turn rate", "[core][character]") {
    constexpr f32 RateRadPerSec = std::numbers::pi_v<f32>;
    const f32 MaxStepRad = RateRadPerSec * TickSec;
    CHECK(core::FacingTurnStepRad(2.0f, RateRadPerSec, TickSec) == Catch::Approx(MaxStepRad));
    CHECK(core::FacingTurnStepRad(-2.0f, RateRadPerSec, TickSec) == Catch::Approx(-MaxStepRad));
    const f32 Near = core::FacingTurnStepRad(0.02f, RateRadPerSec, TickSec);
    CHECK(Near > 0.0f);
    CHECK(Near < 0.02f);
}

TEST_CASE("Facing before accelerating turns a start behind the character into a pivot", "[core][character]") {
    core::GroundMoveLimits Limits = WalkerLimits();
    Limits.FaceBeforeAccelerating = true;
    const core::Vec2 Behind{0.0f, -1.25f};
    CHECK(glm::length(core::StepGroundVelocity(core::Vec2{0.0f, 0.0f}, Behind, Ahead, true, Limits, TickSec)) == 0.0f);
    CHECK(
        glm::length(
            core::StepGroundVelocity(core::Vec2{0.0f, 0.0f}, Behind, core::Vec2{1.0f, 0.0f}, true, Limits, TickSec)
        ) < 1e-6f
    );
    CHECK(
        glm::length(
            core::StepGroundVelocity(core::Vec2{0.0f, 0.0f}, Behind, core::Vec2{0.0f, -1.0f}, true, Limits, TickSec)
        ) == Catch::Approx(Limits.AccelerationMps2 * TickSec)
    );
    CHECK(core::StepGroundVelocity(core::Vec2{0.0f, 1.25f}, Behind, Ahead, true, Limits, TickSec).y < 1.25f);
}
