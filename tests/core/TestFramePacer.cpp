#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <vector>

#include "plana/core/FramePacer.h"
#include "plana/core/Timer.h"

using namespace plana;

namespace {

constexpr f64 Tick = 1.0 / 60.0;

struct PacedRun {
    u32 MinTicks = 1000;
    u32 MaxTicks = 0;
    u32 UnevenFrames = 0;  // Frames whose tick count differs from the previous frame's.
    f64 MeasuredSec = 0.0;
    f64 AdvancedSec = 0.0;
};

[[nodiscard]] PacedRun RunPattern(const std::vector<f64>& Pattern, u32 FrameCount, u32 WarmupFrames) {
    core::FramePacer Pacer(Tick);
    core::FixedTimestepStepper Stepper(Tick);
    PacedRun Run{};
    u32 Previous = 0;
    for (u32 Frame = 0; Frame < FrameCount; ++Frame) {
        const f64 Measured = Pattern[Frame % Pattern.size()];
        const f64 Advanced = Pacer.Advance(Measured);
        const u32 Ticks = Stepper.Advance(Advanced).Ticks;
        Run.MeasuredSec += Measured;
        Run.AdvancedSec += Advanced;
        if (Frame >= WarmupFrames) {
            Run.MinTicks = std::min(Run.MinTicks, Ticks);
            Run.MaxTicks = std::max(Run.MaxTicks, Ticks);
            Run.UnevenFrames += Ticks != Previous ? 1u : 0u;
        }
        Previous = Ticks;
    }
    return Run;
}

struct DrawnSteps {
    f64 MinStepSec = 1.0e9;
    f64 MaxStepSec = 0.0;
    f64 MeasuredSec = 0.0;
    f64 AdvancedSec = 0.0;
};

[[nodiscard]] DrawnSteps DrawPattern(const std::vector<f64>& Pattern, u32 FrameCount, u32 WarmupFrames) {
    core::FramePacer Pacer(Tick);
    core::FixedTimestepStepper Stepper(Tick);
    DrawnSteps Run{};
    f64 PreviousDrawnSec = 0.0;
    for (u32 Frame = 0; Frame < FrameCount; ++Frame) {
        const f64 Measured = Pattern[Frame % Pattern.size()];
        const f64 Advanced = Pacer.Advance(Measured);
        const core::FixedStepResult Step = Stepper.Advance(Advanced);
        const f64 DrawnSec = (static_cast<f64>(Stepper.GetTotalTicks()) + Step.Alpha) * Tick;
        Run.MeasuredSec += Measured;
        Run.AdvancedSec += Advanced;
        if (Frame >= WarmupFrames) {
            Run.MinStepSec = std::min(Run.MinStepSec, DrawnSec - PreviousDrawnSec);
            Run.MaxStepSec = std::max(Run.MaxStepSec, DrawnSec - PreviousDrawnSec);
        }
        PreviousDrawnSec = DrawnSec;
    }
    return Run;
}

}  // namespace

TEST_CASE("Frame pacer keeps an even pace when vsync blocks in bursts", "[core][timer]") {
    SECTION("every second frame") {
        const std::vector<f64> Pattern{0.0062, 0.02713};
        const PacedRun Run = RunPattern(Pattern, 1200, 60);
        CHECK(Run.MinTicks == 1u);
        CHECK(Run.MaxTicks == 1u);
        CHECK(std::abs(Run.AdvancedSec - Run.MeasuredSec) < Tick * 2.0);
    }
    SECTION("every third frame") {
        const DrawnSteps Run = DrawPattern({0.001, 0.001, 0.048}, 1200, 120);
        CHECK(Run.MinStepSec > Tick * 0.9);
        CHECK(Run.MaxStepSec < Tick * 1.1);
    }
}

TEST_CASE("Frame pacer follows real time at 59.94 Hz with rare whole-tick corrections", "[core][timer]") {
    const std::vector<f64> Pattern{1001.0 / 60000.0};
    const PacedRun Run = RunPattern(Pattern, 6000, 60);
    CHECK(Run.MaxTicks <= 2u);
    CHECK(Run.MinTicks == 1u);
    CHECK(Run.UnevenFrames <= 14u);  // About one extra tick per 1000 frames: two changes each.
    CHECK(std::abs(Run.AdvancedSec - Run.MeasuredSec) < Tick * 2.0);
}

TEST_CASE("Frame pacer keeps real time at other refresh rates", "[core][timer]") {
    const std::vector<f64> Pattern144{0.003, 2.0 / 144.0 - 0.003};
    const PacedRun Fast = RunPattern(Pattern144, 3000, 60);
    CHECK(Fast.MaxTicks <= 1u);
    CHECK(std::abs(Fast.AdvancedSec - Fast.MeasuredSec) < Tick * 2.0);

    const std::vector<f64> Pattern30{1.0 / 30.0};
    const PacedRun Slow = RunPattern(Pattern30, 600, 60);
    CHECK(Slow.MinTicks == 2u);
    CHECK(Slow.MaxTicks == 2u);
}

TEST_CASE("Frame pacer catches up at once after a hitch", "[core][timer]") {
    core::FramePacer Pacer(Tick);
    for (u32 Frame = 0; Frame < 60; ++Frame) {
        Pacer.Advance(Tick);
    }
    CHECK(Pacer.Advance(0.25) > 0.25 - Tick);
    CHECK(std::abs(Pacer.Advance(Tick) - Tick) < 1e-9);
}

TEST_CASE("Frame pacer draws even steps at a steady rate near the tick rate", "[core][timer]") {
    for (const f64 RateHz : {56.0, 60.0, 62.0, 65.0, 66.0, 72.0, 144.0}) {
        const f64 FrameSec = 1.0 / RateHz;
        const DrawnSteps Run = DrawPattern({FrameSec}, 3000, 200);
        INFO(RateHz << " Hz: drawn step " << Run.MinStepSec / FrameSec << " to " << Run.MaxStepSec / FrameSec);
        CHECK(Run.MinStepSec > FrameSec * 0.9);
        CHECK(Run.MaxStepSec < FrameSec * 1.1);
        CHECK(std::abs(Run.AdvancedSec - Run.MeasuredSec) < Tick * 2.0);
    }
}

TEST_CASE("Frame pacer draws even steps when vsync blocks in bursts", "[core][timer]") {
    const DrawnSteps Run = DrawPattern({0.0062, 0.02713}, 3000, 200);
    CHECK(Run.MinStepSec > Tick * 0.9);
    CHECK(Run.MaxStepSec < Tick * 1.1);
}
