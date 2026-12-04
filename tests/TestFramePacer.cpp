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
    f64 MeasuredSeconds = 0.0;
    f64 AdvancedSeconds = 0.0;
};

// Feeds FrameCount frames whose measured time repeats Pattern; stats count after WarmupFrames.
[[nodiscard]] PacedRun RunPattern(const std::vector<f64>& Pattern, u32 FrameCount, u32 WarmupFrames) {
    core::FramePacer Pacer(Tick);
    core::FixedTimestepStepper Stepper(Tick);
    PacedRun Run{};
    u32 Previous = 0;
    for (u32 Frame = 0; Frame < FrameCount; ++Frame) {
        const f64 Measured = Pattern[Frame % Pattern.size()];
        const f64 Advanced = Pacer.Advance(Measured);
        const u32 Ticks = Stepper.Advance(Advanced).Ticks;
        Run.MeasuredSeconds += Measured;
        Run.AdvancedSeconds += Advanced;
        if (Frame >= WarmupFrames) {
            Run.MinTicks = std::min(Run.MinTicks, Ticks);
            Run.MaxTicks = std::max(Run.MaxTicks, Ticks);
            Run.UnevenFrames += Ticks != Previous ? 1u : 0u;
        }
        Previous = Ticks;
    }
    return Run;
}

}  // namespace

TEST_CASE("Frame pacer runs one tick per frame when vsync blocks in bursts", "[core][timer]") {
    SECTION("every second frame") {
        const std::vector<f64> Pattern{0.0062, 0.02713};
        const PacedRun Run = RunPattern(Pattern, 1200, 60);
        CHECK(Run.MinTicks == 1u);
        CHECK(Run.MaxTicks == 1u);
        CHECK(std::abs(Run.AdvancedSeconds - Run.MeasuredSeconds) < Tick * 2.0);
    }
    SECTION("every third frame") {
        const std::vector<f64> Pattern{0.001, 0.001, 0.048};
        const PacedRun Run = RunPattern(Pattern, 1200, 120);
        CHECK(Run.MinTicks == 1u);
        CHECK(Run.MaxTicks == 1u);
    }
}

TEST_CASE("Frame pacer follows real time at 59.94 Hz with rare whole-tick corrections", "[core][timer]") {
    const std::vector<f64> Pattern{1001.0 / 60000.0};
    const PacedRun Run = RunPattern(Pattern, 6000, 60);
    CHECK(Run.MaxTicks <= 2u);
    CHECK(Run.MinTicks == 1u);
    CHECK(Run.UnevenFrames <= 14u);  // About one extra tick per 1000 frames: two changes each.
    CHECK(std::abs(Run.AdvancedSeconds - Run.MeasuredSeconds) < Tick * 2.0);
}

TEST_CASE("Frame pacer keeps real time at other refresh rates", "[core][timer]") {
    const std::vector<f64> Pattern144{0.003, 2.0 / 144.0 - 0.003};
    const PacedRun Fast = RunPattern(Pattern144, 3000, 60);
    CHECK(Fast.MaxTicks <= 1u);
    CHECK(std::abs(Fast.AdvancedSeconds - Fast.MeasuredSeconds) < Tick * 2.0);

    const std::vector<f64> Pattern30{1.0 / 30.0};
    const PacedRun Slow = RunPattern(Pattern30, 600, 60);
    CHECK(Slow.MinTicks == 2u);
    CHECK(Slow.MaxTicks == 2u);
}

TEST_CASE("Frame pacer catches up at once after a hitch", "[core][timer]") {
    core::FramePacer Pacer(Tick);
    for (u32 Frame = 0; Frame < 60; ++Frame) {
        (void)Pacer.Advance(Tick);
    }
    CHECK(Pacer.Advance(0.25) > 0.25 - Tick);
    CHECK(std::abs(Pacer.Advance(Tick) - Tick) < 1e-9);
}
