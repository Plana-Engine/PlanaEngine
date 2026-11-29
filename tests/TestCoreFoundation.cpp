#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <mutex>
#include <string>
#include <vector>

#include "plana/core/Assert.h"
#include "plana/core/Log.h"
#include "plana/core/Math.h"
#include "plana/core/Timer.h"

TEST_CASE("WorldPos64 preserves sub-millimeter precision at open-world distances", "[core][math]") {
    using plana::core::Vec3;
    using plana::core::WorldPos64;

    const WorldPos64 CameraOrigin{250000.0, 120.5, -180000.0};
    const Vec3 ExpectedOffset{0.0025f, 1.75f, -0.005f};
    const WorldPos64 EntityPos = CameraOrigin.Translated(ExpectedOffset);

    const Vec3 Relative = EntityPos.ToCameraRelative(CameraOrigin);
    REQUIRE(Relative.x == Catch::Approx(ExpectedOffset.x).margin(1e-6f));
    REQUIRE(Relative.y == Catch::Approx(ExpectedOffset.y).margin(1e-6f));
    REQUIRE(Relative.z == Catch::Approx(ExpectedOffset.z).margin(1e-6f));

    const plana::f64 Distance = CameraOrigin.DistanceTo(EntityPos);
    REQUIRE(Distance == Catch::Approx(glm::length(ExpectedOffset)).margin(1e-5));
}

TEST_CASE("FixedTimestepStepper accumulates deterministically and clamps spiral of death",
          "[core][timer]") {
    plana::core::FixedTimestepStepper Stepper(1.0 / 60.0, 4);

    const auto Res1 = Stepper.Advance(1.0 / 120.0);
    REQUIRE(Res1.Ticks == 0);
    REQUIRE(Res1.Alpha == Catch::Approx(0.5).margin(1e-6));

    const auto Res2 = Stepper.Advance(1.0 / 120.0);
    REQUIRE(Res2.Ticks == 1);
    REQUIRE(Res2.Alpha == Catch::Approx(0.0).margin(1e-6));
    REQUIRE(Stepper.GetTotalTicks() == 1);

    const auto Res3 = Stepper.Advance(1.0);
    REQUIRE(Res3.Ticks == 4);
    REQUIRE(Stepper.GetTotalTicks() == 5);
}

TEST_CASE("Logger custom sink and AssertionHandler capture diagnostics", "[core][log][assert]") {
    const bool PrevConsole = plana::core::Logger::IsConsoleEnabled();
    plana::core::Logger::SetConsoleEnabled(false);
    plana::core::Logger::SetMinLevel(plana::core::LogLevel::Debug);

    std::mutex LogMutex;
    std::vector<std::string> Messages;
    const plana::u64 SinkId = plana::core::Logger::AddSink([&](const plana::core::LogRecord& Rec) {
        std::scoped_lock Lock(LogMutex);
        Messages.emplace_back(Rec.Message);
    });

    PLANA_LOG_INFO("Test", "Hello M0 {}", 42);
    REQUIRE(Messages.size() == 1);
    REQUIRE(Messages[0] == "Hello M0 42");

    plana::core::Logger::RemoveSink(SinkId);

    bool AssertionCaught = false;
    std::string CaughtExpr;
    plana::core::SetAssertionHandler([&](const plana::core::AssertionInfo& Info) {
        AssertionCaught = true;
        CaughtExpr = std::string(Info.Expression);
        return plana::core::AssertionAction::Ignore;
    });

    PLANA_VERIFY(2 + 2 == 5, "Math broken: {}", 4);
    REQUIRE(AssertionCaught);
    REQUIRE(CaughtExpr == "2 + 2 == 5");

    plana::core::ResetAssertionHandler();
    plana::core::Logger::SetConsoleEnabled(PrevConsole);
}
