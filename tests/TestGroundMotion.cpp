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
    for (int Tick = 0; Tick < 40; ++Tick) {
        Velocity = core::StepGroundVelocity(Velocity, Desired, Ahead, true, Limits, TickSec);
        const f32 NextHeading = HeadingRad(Velocity);
        CHECK(std::abs(NextHeading - Heading) <= Limits.TurnRateRadPerSec * TickSec + 1e-5f);
        CHECK(glm::length(Velocity) == Catch::Approx(1.5f).margin(1e-4f));
        Heading = NextHeading;
    }
    // Half a second at 180 degrees a second turns most of the quarter turn; the last few degrees ease in.
    CHECK(Heading == Catch::Approx(std::numbers::pi_v<f32> * 0.5f).margin(0.02f));
}

TEST_CASE(
    "Easing off to a slower pace and stopping use the deceleration, reversing the acceleration",
    "[core][character]"
) {
    const core::GroundMoveLimits Limits = WalkerLimits();
    const core::Vec2 Sprint{0.0f, 2.5f};
    // Sprint to walk along the same way.
    CHECK(
        core::StepGroundVelocity(Sprint, core::Vec2{0.0f, 1.25f}, Ahead, true, Limits, TickSec).y ==
        Catch::Approx(2.5f - Limits.DecelerationMps2 * TickSec)
    );
    // No input.
    CHECK(
        core::StepGroundVelocity(Sprint, core::Vec2{0.0f, 0.0f}, Ahead, false, Limits, TickSec).y ==
        Catch::Approx(2.5f - Limits.DecelerationMps2 * TickSec)
    );
    // A reversal is braked, not swung around.
    const core::Vec2 Reversed = core::StepGroundVelocity(Sprint, core::Vec2{0.0f, -2.5f}, Ahead, true, Limits, TickSec);
    CHECK(Reversed.x == Catch::Approx(0.0f).margin(1e-6f));
    CHECK(Reversed.y == Catch::Approx(2.5f - Limits.AccelerationMps2 * TickSec));
    // Speeding up.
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

TEST_CASE("Facing eases toward the target, never faster than the turn rate", "[core][character]") {
    constexpr f32 RateRadPerSec = std::numbers::pi_v<f32>;
    const f32 MaxStepRad = RateRadPerSec * TickSec;
    // Far from the target: the full step.
    CHECK(core::FacingTurnStepRad(2.0f, RateRadPerSec, TickSec) == Catch::Approx(MaxStepRad));
    CHECK(core::FacingTurnStepRad(-2.0f, RateRadPerSec, TickSec) == Catch::Approx(-MaxStepRad));
    // Close to it: a fraction of what is left (ease out), never past it.
    const f32 Near = core::FacingTurnStepRad(0.02f, RateRadPerSec, TickSec);
    CHECK(Near > 0.0f);
    CHECK(Near < 0.02f);
}

TEST_CASE("Facing before accelerating turns a start behind the character into a pivot", "[core][character]") {
    core::GroundMoveLimits Limits = WalkerLimits();
    Limits.FaceBeforeAccelerating = true;
    const core::Vec2 Behind{0.0f, -1.25f};
    // Standing and facing away: no speed yet.
    CHECK(glm::length(core::StepGroundVelocity(core::Vec2{0.0f, 0.0f}, Behind, Ahead, true, Limits, TickSec)) == 0.0f);
    // Facing sideways to it: still none.
    CHECK(
        glm::length(
            core::StepGroundVelocity(core::Vec2{0.0f, 0.0f}, Behind, core::Vec2{1.0f, 0.0f}, true, Limits, TickSec)
        ) < 1e-6f
    );
    // Facing it: the full acceleration.
    CHECK(
        glm::length(
            core::StepGroundVelocity(core::Vec2{0.0f, 0.0f}, Behind, core::Vec2{0.0f, -1.0f}, true, Limits, TickSec)
        ) == Catch::Approx(Limits.AccelerationMps2 * TickSec)
    );
    // Walking ahead and asked to go back: it brakes.
    CHECK(core::StepGroundVelocity(core::Vec2{0.0f, 1.25f}, Behind, Ahead, true, Limits, TickSec).y < 1.25f);
}
