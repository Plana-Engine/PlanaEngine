#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "TestRuntimeConfig.h"
#include "plana/core/Json.h"
#include "plana/runtime/Runtime.h"

// Overload handling: when frames come slower than the fixed ticks can catch up (more than RuntimeConfig::
// MaxTicksPerFrame ticks owed), the runtime drops the extra time and says so in RuntimeStats and Inspect "ticks",
// next to the per-tick CPU time and the ticks each frame ran.

namespace {

using namespace plana;

constexpr f64 TickSec = 1.0 / 60.0;

}  // namespace

TEST_CASE("One tick per frame keeps up: no simulation time is dropped", "[runtime][tick_budget]") {
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-tick-budget")));
    REQUIRE(Engine.StepFrames(5) == 5);
    const runtime::RuntimeStats& Stats = Engine.GetStats();
    CHECK(Stats.LastFrameTicks == 1u);
    CHECK(Stats.MaxFrameTicks == 1u);
    CHECK(Stats.TimedTicks == 5u);
    CHECK(Stats.AverageTickTimeMs > 0.0);
    CHECK(Stats.MaxTickTimeMs >= Stats.AverageTickTimeMs);
    CHECK(Stats.DroppedSimTimeSec == 0.0);
    CHECK(Stats.FramesWithDroppedSimTime == 0u);
    const core::Json Ticks = Engine.Inspect()["stats"]["ticks"];
    CHECK(Ticks["tick_budget_ms"].AsF64().value_or(0.0) == Catch::Approx(TickSec * 1000.0));
    CHECK(Ticks["dropped_sim_time_sec"].AsF64().value_or(0.0) == 0.0);
    Engine.Shutdown();
}

TEST_CASE("Frames owing more than MaxTicksPerFrame ticks drop the rest and count it", "[runtime][tick_budget]") {
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-tick-budget-overload");
    // Half a second per frame owes 30 ticks; at most 3 run.
    Config.DeterministicFrameDeltaSec = 0.5;
    Config.MaxTicksPerFrame = 3;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    REQUIRE(Engine.StepFrames(2) == 2);

    const runtime::RuntimeStats& Stats = Engine.GetStats();
    CHECK(Stats.SimTicksExecuted == 6u);
    CHECK(Stats.LastFrameTicks == 3u);
    CHECK(Stats.MaxFrameTicks == 3u);
    CHECK(Stats.TimedTicks == 6u);
    CHECK(Stats.FramesWithDroppedSimTime == 2u);
    CHECK(Stats.DroppedSimTimeSec == Catch::Approx(2.0 * (0.5 - 3.0 * TickSec)).margin(1.0e-9));

    const core::Json Ticks = Engine.Inspect()["stats"]["ticks"];
    CHECK(Ticks["max_ticks_per_frame"].AsU32().value_or(0) == 3u);
    CHECK(Ticks["frames_with_dropped_sim_time"].AsU64().value_or(0) == 2u);
    CHECK(Ticks["dropped_sim_time_sec"].AsF64().value_or(0.0) == Catch::Approx(Stats.DroppedSimTimeSec));
    Engine.Shutdown();
}
