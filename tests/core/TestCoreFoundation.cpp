#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <mutex>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "plana/core/Assert.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Log.h"
#include "plana/core/LogHistory.h"
#include "plana/core/Math.h"
#include "plana/core/Random.h"
#include "plana/core/StringId.h"
#include "plana/core/Timer.h"
#include "plana/gameplay/GameLog.h"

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

    REQUIRE(Result2.DroppedSec == 0.0);

    const auto Result3 = Stepper.Advance(1.0);
    REQUIRE(Result3.Ticks == 4);
    REQUIRE(Stepper.GetTotalTicks() == 5);
    // Owed 1 s, kept 4 ticks: the rest is reported as dropped.
    REQUIRE(Result3.DroppedSec == Catch::Approx(1.0 - (4.0 / 60.0)).margin(1e-9));
}

TEST_CASE("Logger custom sink and AssertionHandler capture diagnostics", "[core][log][assert]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    plana::core::Logger::SetMinLevel(plana::core::LogLevel::Debug);

    std::mutex LogMutex;
    std::vector<std::string> Messages;
    const plana::u64 SinkId = plana::core::Logger::AddSink([&](const plana::core::LogRecord& Record) {
        std::scoped_lock Lock(LogMutex);
        Messages.emplace_back(Record.Message);
    });

    PLANA_LOG_INFO(Test, "Hello log {}", 42);
    REQUIRE(Messages.size() == 1);
    REQUIRE(Messages[0] == "Hello log 42");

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
}

TEST_CASE("RandomStream is deterministic, key-sensitive and in range", "[core][random][guardrails]") {
    using plana::core::RandomStream;

    // Same keys -> same sequence; any key change -> a different one (GameWorld::MakeTickRandom keys).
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
    for (plana::i32 Index = 0; Index < 1000; ++Index) {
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
        History.Add(LogRecord{.Level = Level, .Category = plana::core::LogCategory::Test, .Message = Message});
    };
    Add(LogLevel::Info, "one");
    Add(LogLevel::Warn, "two");
    Add(LogLevel::Error, "three");
    Add(LogLevel::Info, "four");
    Add(LogLevel::Warn, "five");

    // Capacity 3: lines 1 and 2 are gone and reported as dropped.
    const plana::core::LogHistoryReadResult All = History.Read(0, LogLevel::Debug, 10);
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
    CHECK(History.Read(All.LastSequence, LogLevel::Debug, 10).Entries.empty());
    CHECK(History.CountAfter(3, LogLevel::Warn) == 1u);
    CHECK(History.CountAfter(0, LogLevel::Error) == 1u);

    // Lines logged through the Logger reach the history, with the source file of warnings.
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    PLANA_LOG_WARN(Test, "log history marker {}", 7);
    const plana::core::LogHistoryReadResult Logged = History.Read(5, LogLevel::Warn, 10);
    REQUIRE(Logged.Entries.size() == 1u);
    CHECK(Logged.Entries.front().Message == "log history marker 7");
    CHECK(Logged.Entries.front().Source.starts_with("TestCoreFoundation.cpp:"));

    LogLevel Parsed = LogLevel::Info;
    CHECK(plana::core::TryParseLogLevel("Warning", Parsed));
    CHECK(Parsed == LogLevel::Warn);
    CHECK_FALSE(plana::core::TryParseLogLevel("loud", Parsed));
}

TEST_CASE("Log levels are set per category and game code logs as Game", "[core][log]") {
    using plana::core::LogCategory;
    using plana::core::Logger;
    using plana::core::LogLevel;

    const plana::test::ScopedConsoleSilence ConsoleSilence;
    std::array<LogLevel, plana::core::LogCategoryCount> SavedLevels{};
    for (const LogCategory Category : plana::core::EnumValues<LogCategory>) {
        SavedLevels[static_cast<plana::usize>(Category)] = Logger::GetMinLevel(Category);
    }

    std::mutex LogMutex;
    std::vector<std::pair<LogCategory, std::string>> Lines;
    const plana::u64 SinkId = Logger::AddSink([&](const plana::core::LogRecord& Record) {
        std::scoped_lock Lock(LogMutex);
        Lines.emplace_back(Record.Category, std::string(Record.Message));
    });

    Logger::SetMinLevel(LogLevel::Info);
    Logger::SetMinLevel(LogCategory::Physics, LogLevel::Debug);
    CHECK(Logger::GetMinLevel(LogCategory::Physics) == LogLevel::Debug);
    CHECK(Logger::GetMinLevel(LogCategory::Render) == LogLevel::Info);
    CHECK(Logger::IsEnabled(LogLevel::Debug, LogCategory::Physics));
    CHECK_FALSE(Logger::IsEnabled(LogLevel::Debug, LogCategory::Render));
    CHECK_FALSE(Logger::IsEnabled(LogLevel::Off, LogCategory::Render));

    PLANA_LOG_DEBUG(Physics, "physics debug {}", 1);
    PLANA_LOG_DEBUG(Render, "render debug {}", 2);
    PLANA_GAME_LOG_INFO("game info {}", 3);
    PLANA_GAME_LOG_DEBUG("game debug {}", 4);
    Logger::SetMinLevel(LogCategory::Game, LogLevel::Error);
    PLANA_GAME_LOG_WARN("game warn {}", 5);

    Logger::RemoveSink(SinkId);
    for (const LogCategory Category : plana::core::EnumValues<LogCategory>) {
        Logger::SetMinLevel(Category, SavedLevels[static_cast<plana::usize>(Category)]);
    }

    const std::vector<std::pair<LogCategory, std::string>> Expected = {
        {LogCategory::Physics, "physics debug 1"},
        {LogCategory::Game, "game info 3"},
    };
    CHECK(Lines == Expected);
    CHECK(Logger::CategoryToString(LogCategory::Game) == "Game");
    CHECK(Logger::CategoryToString(LogCategory::DevTools) == "DevTools");
}

namespace {

using plana::operator""_id;
using plana::core::StringId;
using plana::core::StringIdHasher;

inline constexpr StringId Jump = "jump"_id;

// A std::string or a C string never turns into a StringId by itself: mixing names and text is a compile error.
static_assert(!std::is_constructible_v<StringId, std::string>);
static_assert(!std::is_convertible_v<const char*, StringId>);
static_assert(!std::is_convertible_v<std::string_view, StringId>);
static_assert(sizeof(StringId) == sizeof(plana::u64));
static_assert(Jump == StringId::HashOf("jump"));
static_assert(Jump != "Jump"_id);
static_assert(""_id.IsEmpty());
static_assert(StringId{}.IsEmpty());

}  // namespace

TEST_CASE("StringId values are the FNV-1a hash of the text, the same in every run", "[core][string_id]") {
    // Known answers: replays, saves and network messages store these numbers, so they must never change.
    CHECK(Jump.GetValue() == 0xeb1776ddf832a4cdULL);
    CHECK(StringId::FromText("default").GetValue() == 0xebada5168620c5feULL);
}

TEST_CASE("StringId from text equals the literal and gives its text back", "[core][string_id]") {
    const std::string ReadFromData = "jump";
    const StringId FromData = StringId::FromText(ReadFromData);

    CHECK(FromData == Jump);
    CHECK(FromData.GetText() == "jump");
    CHECK_FALSE(FromData.IsEmpty());
    CHECK(StringId::FromText("run") != Jump);
}

TEST_CASE("StringId literals record their text before main", "[core][string_id]") {
    // This name appears nowhere else and never goes through FromText.
    constexpr StringId OnlyInCode = "string_id_test_only_in_code"_id;

    CHECK(OnlyInCode.GetText() == "string_id_test_only_in_code");
}

TEST_CASE("The empty StringId names nothing", "[core][string_id]") {
    CHECK(StringId::FromText("").IsEmpty());
    CHECK(StringId::FromText("") == StringId{});
    CHECK(StringId{}.GetText().empty());
    CHECK(StringId::FromText("a") != StringId{});
}

TEST_CASE("StringId keys hash maps and orders by value", "[core][string_id]") {
    std::unordered_map<StringId, plana::i32, StringIdHasher> Counts;
    Counts[Jump] = 1;
    Counts[StringId::FromText("jump")] += 1;
    Counts["crouch"_id] = 5;

    CHECK(Counts.size() == 2);
    CHECK(Counts.at(Jump) == 2);
    CHECK(StringIdHasher{}(Jump) == static_cast<plana::usize>(Jump.GetValue()));

    const StringId Lower = Jump.GetValue() < "crouch"_id.GetValue() ? Jump : "crouch"_id;
    const StringId Higher = Lower == Jump ? "crouch"_id : Jump;
    CHECK(Lower < Higher);
}
