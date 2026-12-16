#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <thread>
#include <vector>

#include "TestRuntimeConfig.h"
#include "TestSystem.h"
#include "plana/core/Json.h"
#include "plana/runtime/FrameHistory.h"
#include "plana/runtime/Runtime.h"

namespace {

using namespace plana;

runtime::FrameSample MakeSample(u64 FrameIndex, f64 WallMs) {
    return runtime::FrameSample{.FrameIndex = FrameIndex, .WallMs = WallMs};
}

}  // namespace

TEST_CASE("FrameHistory keeps the newest frames and finds the slowest and percentiles", "[runtime][perf]") {
    runtime::FrameHistory History;
    CHECK(History.GetCount() == 0u);
    CHECK(History.FindSlowest() == nullptr);
    CHECK(History.GetWallMsPercentile(0.99) == 0.0);

    for (u64 Frame = 1; Frame <= 100; ++Frame) {
        History.Add(MakeSample(Frame, static_cast<f64>(Frame)));
    }
    CHECK(History.GetCount() == 100u);
    CHECK(History.Get(0).FrameIndex == 1u);
    CHECK(History.GetWallMsPercentile(0.50) == Catch::Approx(50.0));
    CHECK(History.GetWallMsPercentile(0.95) == Catch::Approx(95.0));
    CHECK(History.GetWallMsPercentile(0.99) == Catch::Approx(99.0));
    CHECK(History.GetWallMsPercentile(1.0) == Catch::Approx(100.0));
    const runtime::FrameSample* const Slowest = History.FindSlowest();
    REQUIRE(Slowest != nullptr);
    CHECK(Slowest->FrameIndex == 100u);

    // Past capacity the oldest frames drop out: frame 100 (the slowest) goes once Capacity newer frames arrive.
    for (u64 Frame = 101; Frame <= 100 + runtime::FrameHistory::Capacity; ++Frame) {
        History.Add(MakeSample(Frame, 1.0));
    }
    CHECK(History.GetCount() == runtime::FrameHistory::Capacity);
    CHECK(History.Get(0).FrameIndex == 101u);
    CHECK(History.Get(History.GetCount() - 1).FrameIndex == 100u + runtime::FrameHistory::Capacity);
    CHECK(History.GetWallMsPercentile(0.99) == Catch::Approx(1.0));

    History.Clear();
    CHECK(History.GetCount() == 0u);
}

TEST_CASE("perf_inspect names the system that made the slowest recent frame slow", "[runtime][perf]") {
    runtime::Runtime Engine;
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-frame-history");
    Config.DeterministicClock = true;
    REQUIRE(Engine.Initialize(Config));

    u64 Runs = 0;
    const test::ScopedTestSystem Stall(
        Engine,
        {
            .Name = "test.stall_third_frame",
            .Stage = world::SystemStage::PostPhysics,
            .Run = [&Runs](world::SystemContext&) {
                if (++Runs == 3) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(30));
                }
            },
        }
    );
    REQUIRE(Engine.StepFrames(6) == 6);

    const runtime::FrameHistory& History = Engine.GetFrameHistory();
    REQUIRE(History.GetCount() == 6u);
    const runtime::FrameSample* const Slowest = History.FindSlowest();
    REQUIRE(Slowest != nullptr);
    CHECK(Slowest->FrameIndex == 3u);
    CHECK(Slowest->Ticks == 1u);
    CHECK(Slowest->SlowestSystems[0].System.GetText() == "test.stall_third_frame");
    CHECK(Slowest->SlowestSystems[0].Ms >= 30.0);
    CHECK(Slowest->StageMs[static_cast<usize>(world::SystemStage::PostPhysics)] >= 30.0);

    const core::Json Snapshot = Engine.CapturePerformanceSnapshot({.TopSystems = 1});
    const core::Json& Frame = Snapshot["slowest_recent_frame"];
    CHECK(Frame["frame"] == 3u);
    CHECK(Frame["slowest_systems"][0]["name"] == "test.stall_third_frame");
    CHECK(Frame["stages_ms"]["PostPhysics"].AsF64().value_or(0.0) >= 30.0);
    CHECK(Snapshot["frame_wall_time_ms"]["recent_frames"] == 6u);
    CHECK(Snapshot["frame_wall_time_ms"]["recent_p99_ms"].AsF64().value_or(0.0) >= 30.0);

    const core::Json& Systems = Snapshot["systems_ms"];
    REQUIRE(Systems.Size() == 1u);
    CHECK(Systems[0]["name"] == "test.stall_third_frame");
    CHECK(Systems[0]["stage"] == "PostPhysics");
    CHECK(Systems[0]["runs"] == 6u);
    CHECK(Systems[0]["max_ms"].AsF64().value_or(0.0) >= 30.0);
    CHECK(Engine.CapturePerformanceSnapshot({.TopSystems = 0})["systems_ms"].Size() > 1u);

    const std::vector<runtime::SystemTimingInfo> ByTotal = Engine.GetSystemsByTotalTime(0);
    REQUIRE(ByTotal.size() == Engine.CapturePerformanceSnapshot({.TopSystems = 0})["systems_ms"].Size());
    CHECK(ByTotal.front().Name == "test.stall_third_frame");
    CHECK(ByTotal.front().Stage == world::SystemStage::PostPhysics);
    for (usize Index = 1; Index < ByTotal.size(); ++Index) {
        CHECK(ByTotal[Index - 1].Timing.TotalMs >= ByTotal[Index].Timing.TotalMs);
    }
    CHECK(Engine.GetSystemsByTotalTime(2).size() == 2u);
    Engine.Shutdown();
}
