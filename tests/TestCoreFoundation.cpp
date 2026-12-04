#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Assert.h"
#include "plana/core/Log.h"
#include "plana/core/LogHistory.h"
#include "plana/core/Math.h"
#include "plana/core/Random.h"
#include "plana/core/Timer.h"

TEST_CASE("WorldPosition64 preserves sub-millimeter precision at open-world distances", "[core][math]") {
    using plana::core::Vec3;
    using plana::core::WorldPosition64;

    const WorldPosition64 CameraOrigin{250000.0, 120.5, -180000.0};
    const Vec3 ExpectedOffset{0.0025f, 1.75f, -0.005f};
    const WorldPosition64 EntityPosition = CameraOrigin.Translated(ExpectedOffset);

    const Vec3 Relative = EntityPosition.ToCameraRelative(CameraOrigin);
    REQUIRE(Relative.x == Catch::Approx(ExpectedOffset.x).margin(1e-6f));
    REQUIRE(Relative.y == Catch::Approx(ExpectedOffset.y).margin(1e-6f));
    REQUIRE(Relative.z == Catch::Approx(ExpectedOffset.z).margin(1e-6f));

    const plana::f64 Distance = CameraOrigin.DistanceTo(EntityPosition);
    REQUIRE(Distance == Catch::Approx(glm::length(ExpectedOffset)).margin(1e-5));
}

TEST_CASE("FixedTimestepStepper accumulates deterministically and clamps spiral of death", "[core][timer]") {
    plana::core::FixedTimestepStepper Stepper(1.0 / 60.0, 4);

    const auto Result1 = Stepper.Advance(1.0 / 120.0);
    REQUIRE(Result1.Ticks == 0);
    REQUIRE(Result1.Alpha == Catch::Approx(0.5).margin(1e-6));

    const auto Result2 = Stepper.Advance(1.0 / 120.0);
    REQUIRE(Result2.Ticks == 1);
    REQUIRE(Result2.Alpha == Catch::Approx(0.0).margin(1e-6));
    REQUIRE(Stepper.GetTotalTicks() == 1);

    const auto Result3 = Stepper.Advance(1.0);
    REQUIRE(Result3.Ticks == 4);
    REQUIRE(Stepper.GetTotalTicks() == 5);
}

TEST_CASE("Logger custom sink and AssertionHandler capture diagnostics", "[core][log][assert]") {
    const bool PreviousConsole = plana::core::Logger::IsConsoleEnabled();
    plana::core::Logger::SetConsoleEnabled(false);
    plana::core::Logger::SetMinLevel(plana::core::LogLevel::Debug);

    std::mutex LogMutex;
    std::vector<std::string> Messages;
    const plana::u64 SinkId = plana::core::Logger::AddSink([&](const plana::core::LogRecord& Record) {
        std::scoped_lock Lock(LogMutex);
        Messages.emplace_back(Record.Message);
    });

    PLANA_LOG_INFO("Test", "Hello M0 {}", 42);
    REQUIRE(Messages.size() == 1);
    REQUIRE(Messages[0] == "Hello M0 42");

    plana::core::Logger::RemoveSink(SinkId);

    bool AssertionCaught = false;
    std::string CaughtExpression;
    plana::core::SetAssertionHandler([&](const plana::core::AssertionInfo& Info) {
        AssertionCaught = true;
        CaughtExpression = std::string(Info.Expression);
        return plana::core::AssertionAction::Ignore;
    });

    PLANA_VERIFY(2 + 2 == 5, "Math broken: {}", 4);
    REQUIRE(AssertionCaught);
    REQUIRE(CaughtExpression == "2 + 2 == 5");

    plana::core::ResetAssertionHandler();
    plana::core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE("RandomStream is deterministic, key-sensitive and in range", "[core][random][guardrails]") {
    using plana::core::RandomStream;

    // Same keys -> same sequence; any key change -> a different one (gameplay::MakeTickRandom keys).
    RandomStream First = RandomStream::FromKeys({1U, 42U, 7U});
    RandomStream Second = RandomStream::FromKeys({1U, 42U, 7U});
    RandomStream OtherTick = RandomStream::FromKeys({1U, 43U, 7U});
    RandomStream Swapped = RandomStream::FromKeys({1U, 7U, 42U});
    const plana::u64 FirstValue = First.NextU64();
    CHECK(FirstValue == Second.NextU64());
    CHECK(FirstValue != OtherTick.NextU64());
    CHECK(FirstValue != Swapped.NextU64());

    // Fixed reference value so a platform or compiler difference shows up as a test failure.
    static_assert(RandomStream::FromKeys({0U}).NextU64() == 0xA706DD2F4D197E6FULL);

    RandomStream Stream = RandomStream::FromKeys({99U});
    for (int Index = 0; Index < 1000; ++Index) {
        const plana::f32 Unit = Stream.NextFloat01();
        CHECK((Unit >= 0.0f && Unit < 1.0f));
        const plana::f32 Ranged = Stream.NextFloatInRange(-2.0f, 3.0f);
        CHECK((Ranged >= -2.0f && Ranged < 3.0f));
        const plana::i32 Die = Stream.NextIntInRange(1, 6);
        CHECK((Die >= 1 && Die <= 6));
    }
    CHECK(Stream.NextIntInRange(5, 5) == 5);
    CHECK(Stream.NextIntInRange(5, 1) == 5);
}

TEST_CASE("Log history keeps the newest lines and reads only what is new", "[core][log]") {
    using plana::core::LogHistory;
    using plana::core::LogLevel;
    using plana::core::LogRecord;

    LogHistory History(3);
    const auto Add = [&History](LogLevel Level, std::string_view Message) {
        History.Add(LogRecord{.Level = Level, .Category = "Test", .Message = Message});
    };
    Add(LogLevel::Info, "one");
    Add(LogLevel::Warn, "two");
    Add(LogLevel::Error, "three");
    Add(LogLevel::Info, "four");
    Add(LogLevel::Warn, "five");

    // Capacity 3: lines 1 and 2 are gone and reported as dropped.
    const plana::core::LogHistoryReadResult All = History.Read(0, LogLevel::Trace, 10);
    REQUIRE(All.Entries.size() == 3u);
    CHECK(All.Entries.front().Message == "three");
    CHECK(All.Entries.back().Sequence == 5u);
    CHECK(All.LastSequence == 5u);
    CHECK(All.DroppedCount == 2u);
    CHECK(All.Entries.front().Source.empty());  // no source location given

    // Level filter and limit keep the newest matches.
    const plana::core::LogHistoryReadResult Problems = History.Read(0, LogLevel::Warn, 1);
    REQUIRE(Problems.Entries.size() == 1u);
    CHECK(Problems.Entries.front().Message == "five");
    CHECK(Problems.OmittedCount == 1u);

    // Reading after the last sequence returns nothing new.
    CHECK(History.Read(All.LastSequence, LogLevel::Trace, 10).Entries.empty());
    CHECK(History.CountAfter(3, LogLevel::Warn) == 1u);
    CHECK(History.CountAfter(0, LogLevel::Error) == 1u);

    // Lines logged through the Logger reach the history, with the source file of warnings.
    const bool PreviousConsole = plana::core::Logger::IsConsoleEnabled();
    plana::core::Logger::SetConsoleEnabled(false);
    PLANA_LOG_WARN("Test", "log history marker {}", 7);
    plana::core::Logger::SetConsoleEnabled(PreviousConsole);
    const plana::core::LogHistoryReadResult Logged = History.Read(5, LogLevel::Warn, 10);
    REQUIRE(Logged.Entries.size() == 1u);
    CHECK(Logged.Entries.front().Message == "log history marker 7");
    CHECK(Logged.Entries.front().Source.starts_with("TestCoreFoundation.cpp:"));

    LogLevel Parsed = LogLevel::Info;
    CHECK(plana::core::TryParseLogLevel("Warning", Parsed));
    CHECK(Parsed == LogLevel::Warn);
    CHECK_FALSE(plana::core::TryParseLogLevel("loud", Parsed));
}
