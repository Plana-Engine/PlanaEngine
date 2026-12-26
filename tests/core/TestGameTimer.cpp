// GameTimer (plana/core/GameTimer.h): a countdown a game system advances with the tick's time.

#include <catch2/catch_test_macros.hpp>

#include "plana/core/GameTimer.h"
#include "plana/core/Json.h"

namespace {

struct RestartProbe {
    plana::core::GameTimer RestartTimer{};

    [[nodiscard]] static const plana::core::TypeDescriptor& DescribeType() {
        static const plana::core::TypeDescriptor Descriptor =
            plana::core::TypeBuilder<RestartProbe>("A component that holds a timer")
                .Field("RestartTimer", &RestartProbe::RestartTimer)
                .Build();
        return Descriptor;
    }
};

}  // namespace

TEST_CASE("A one-shot GameTimer ends on the tick that reaches its duration and stays ended", "[core]") {
    plana::core::GameTimer Timer{.DurationSec = 2.0f};
    CHECK_FALSE(Timer.Tick(1.0f));
    CHECK_FALSE(Timer.IsFinished());
    CHECK(Timer.Tick(1.0f));
    CHECK(Timer.IsFinished());
    CHECK(Timer.ElapsedSec == 2.0f);
    CHECK_FALSE(Timer.Tick(1.0f));
    CHECK(Timer.ElapsedSec == 2.0f);

    Timer.Reset();
    CHECK_FALSE(Timer.IsFinished());
    CHECK(Timer.ElapsedSec == 0.0f);
    CHECK(Timer.Tick(2.5f));
    CHECK(Timer.ElapsedSec == 2.0f);
}

TEST_CASE("A GameTimer of no length is refused, because no tick would end it", "[core]") {
    plana::core::GameTimer Timer{};
    CHECK_FALSE(
        plana::core::GameTimer::DescribeType()
            .PatchFromJson(&Timer, plana::core::Json{{"duration_sec", 0.0}}, plana::core::FieldFilter::Saved)
    );
}

TEST_CASE("A repeating GameTimer ends once per run and keeps the time past each end", "[core]") {
    plana::core::GameTimer Timer{.DurationSec = 1.0f, .Repeating = true};
    CHECK_FALSE(Timer.Tick(0.75f));
    CHECK(Timer.Tick(0.5f));
    CHECK(Timer.ElapsedSec == 0.25f);
    CHECK_FALSE(Timer.IsFinished());
    CHECK_FALSE(Timer.Tick(0.5f));
    CHECK(Timer.Tick(0.25f));
    CHECK(Timer.ElapsedSec == 0.0f);
}

TEST_CASE("A GameTimer is reflected as one object; scene files keep its settings, world_query its count", "[core]") {
    const plana::core::GameTimer Timer{.DurationSec = 8.0f, .Repeating = false, .ElapsedSec = 3.0f};
    const plana::core::TypeDescriptor& Type = plana::core::GameTimer::DescribeType();
    const plana::core::Json Saved = Type.ToJson(&Timer, plana::core::FieldFilter::Saved);
    CHECK(Saved["duration_sec"].AsF32() == 8.0f);
    CHECK(Saved["repeating"].AsBool() == false);
    CHECK(Saved.Find("elapsed_sec") == nullptr);
    const plana::core::Json Inspected = Type.ToJson(&Timer, plana::core::FieldFilter::All);
    CHECK(Inspected["elapsed_sec"].AsF32() == 3.0f);
}

TEST_CASE("A GameTimer inside a component passes the same field filter as the component", "[core]") {
    const RestartProbe Probe{.RestartTimer = {.DurationSec = 2.0f, .ElapsedSec = 1.5f}};
    const plana::core::TypeDescriptor& Type = RestartProbe::DescribeType();
    CHECK_FALSE(Type.ToJson(&Probe, plana::core::FieldFilter::Saved)["restart_timer"].Contains("elapsed_sec"));

    const plana::core::Json Snapshot = Type.ToJson(&Probe, plana::core::FieldFilter::All);
    RestartProbe Restored{};
    REQUIRE(Type.PatchFromJson(&Restored, Snapshot, plana::core::FieldFilter::All));
    CHECK(Restored.RestartTimer.ElapsedSec == 1.5f);
}
