#include <algorithm>
#include <format>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "EditorCommandGroups.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/core/AsciiText.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/LogHistory.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/World.h"

namespace plana::agent {

namespace {

constexpr core::Vec4 DefaultDebugDrawColor{0.25f, 0.95f, 0.40f, 1.0f};

constexpr std::initializer_list<std::string_view> LogLevelNames{"debug", "info", "warn", "error", "fatal"};

core::Json LogMinLevelsJson() {
    core::Json MinLevels = core::Json::MakeObject();
    for (const core::LogCategory Category : core::EnumValues<core::LogCategory>) {
        MinLevels[std::string(core::Logger::CategoryToString(Category))] =
            core::ToLowerAscii(core::Logger::LevelToString(core::Logger::GetMinLevel(Category)));
    }
    return MinLevels;
}

struct LogReadParams {
    u64 AfterSequence = 0;
    u32 Limit = 50;
    std::string MinLevel = "warn";
    std::string Contains;
    std::optional<core::LogCategory> Category;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<LogReadParams>()
                .Field("AfterSequence", &LogReadParams::AfterSequence)
                .Describe("Only lines after this one: last_sequence of the last answer")
                .Field("Limit", &LogReadParams::Limit)
                .Range(1.0, 500.0)
                .Describe("Most lines to return")
                .Field("MinLevel", &LogReadParams::MinLevel)
                .OneOf(LogLevelNames)
                .Describe("This level and worse")
                .Field("Contains", &LogReadParams::Contains)
                .Describe("Only lines with this text, its category or system included")
                .Field("Category", &LogReadParams::Category)
                .Describe("Left out: every category")
                .Build();
        return Descriptor;
    }
};

struct LogSetLevelParams {
    std::string Level;
    std::optional<core::LogCategory> Category;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<LogSetLevelParams>()
                                                           .Field("Level", &LogSetLevelParams::Level)
                                                           .Required()
                                                           .OneOf(LogLevelNames)
                                                           .Describe("The lowest level kept")
                                                           .Field("Category", &LogSetLevelParams::Category)
                                                           .Describe("Left out: every category")
                                                           .Build();
        return Descriptor;
    }
};

struct PerformanceInspectParams {
    u32 TopSystems = 5;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<PerformanceInspectParams>()
                .Field("TopSystems", &PerformanceInspectParams::TopSystems)
                .Describe("How many of the slowest systems to list; 0 is all")
                .Build();
        return Descriptor;
    }
};

struct PerformanceResetParams {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<PerformanceResetParams>().Build();
        return Descriptor;
    }
};

struct DebugDrawLineParams {
    core::WorldPosition64 Start{};
    core::WorldPosition64 End{};
    core::Vec4 Color = DefaultDebugDrawColor;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<DebugDrawLineParams>()
                                                           .Field("Start", &DebugDrawLineParams::Start)
                                                           .Required()
                                                           .Field("End", &DebugDrawLineParams::End)
                                                           .Required()
                                                           .Field("Color", &DebugDrawLineParams::Color)
                                                           .Build();
        return Descriptor;
    }
};

struct DebugDrawBoxParams {
    core::WorldPosition64 Center{};
    core::Vec3 HalfExtents{0.5f, 0.5f, 0.5f};
    core::Vec4 Color = DefaultDebugDrawColor;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<DebugDrawBoxParams>()
                                                           .Field("Center", &DebugDrawBoxParams::Center)
                                                           .Field("HalfExtents", &DebugDrawBoxParams::HalfExtents)
                                                           .Field("Color", &DebugDrawBoxParams::Color)
                                                           .Build();
        return Descriptor;
    }
};

struct DebugDrawSphereParams {
    core::WorldPosition64 Center{};
    f32 Radius = 0.5f;
    core::Vec4 Color = DefaultDebugDrawColor;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<DebugDrawSphereParams>()
                                                           .Field("Center", &DebugDrawSphereParams::Center)
                                                           .Field("Radius", &DebugDrawSphereParams::Radius)
                                                           .Field("Color", &DebugDrawSphereParams::Color)
                                                           .Build();
        return Descriptor;
    }
};

struct DebugDrawAxesParams {
    core::WorldPosition64 Origin{};
    f32 Length = 1.5f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<DebugDrawAxesParams>()
                                                           .Field("Origin", &DebugDrawAxesParams::Origin)
                                                           .Field("Length", &DebugDrawAxesParams::Length)
                                                           .Build();
        return Descriptor;
    }
};

struct DebugDrawParams {
    bool Clear = false;
    std::optional<DebugDrawLineParams> Line;
    std::optional<DebugDrawBoxParams> Box;
    std::optional<DebugDrawSphereParams> Sphere;
    std::optional<DebugDrawAxesParams> Axes;
    bool DepthTest = true;
    std::optional<u32> DurationFrames;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<DebugDrawParams>()
                .Field("Clear", &DebugDrawParams::Clear)
                .Describe("true removes the shapes drawn before")
                .Field("Line", &DebugDrawParams::Line)
                .Describe("Draw a line between two world positions")
                .Field("Box", &DebugDrawParams::Box)
                .Describe("Draw an upright box")
                .Field("Sphere", &DebugDrawParams::Sphere)
                .Describe("Draw a sphere")
                .Field("Axes", &DebugDrawParams::Axes)
                .Describe("Draw the world axes at a point")
                .Field("DepthTest", &DebugDrawParams::DepthTest)
                .Describe("false shows the shapes through what stands in front")
                .Field("DurationFrames", &DebugDrawParams::DurationFrames)
                .AtLeast(1)
                .Describe("How many frames the shapes stay; without it they stay until clear")
                .Build();
        return Descriptor;
    }
};

[[nodiscard]] bool MatchesLogFilter(const core::LogHistoryEntry& Entry, const LogReadParams& Params) {
    if (Params.Category.has_value() && Entry.Category != *Params.Category) {
        return false;
    }
    return Entry.Message.contains(Params.Contains) || Entry.SystemName.contains(Params.Contains) ||
        core::Logger::CategoryToString(Entry.Category).contains(Params.Contains);
}

// The newest Params.Limit lines that match; the older ones that match are only counted.
[[nodiscard]] core::LogHistoryReadResult ReadMatchingLines(
    const core::LogHistory& History,
    const LogReadParams& Params,
    core::LogLevel MinLevel
) {
    constexpr u32 EveryLine = 100000;
    if (Params.Contains.empty() && !Params.Category.has_value()) {
        return History.Read(Params.AfterSequence, MinLevel, Params.Limit);
    }
    core::LogHistoryReadResult Read = History.Read(Params.AfterSequence, MinLevel, EveryLine);
    std::erase_if(Read.Entries, [&Params](const core::LogHistoryEntry& Entry) {
        return !MatchesLogFilter(Entry, Params);
    });
    const usize Omitted = Read.Entries.size() - std::min<usize>(Read.Entries.size(), Params.Limit);
    Read.Entries.erase(Read.Entries.begin(), Read.Entries.begin() + static_cast<std::ptrdiff_t>(Omitted));
    Read.OverLimitCount = Omitted;
    return Read;
}

[[nodiscard]] core::Json DescribeLogLine(const core::LogHistoryEntry& Entry) {
    core::Json Line{
        {"sequence", Entry.Sequence},
        {"level", std::string(core::Logger::LevelToString(Entry.Level))},
        {"category", std::string(core::Logger::CategoryToString(Entry.Category))},
        {"message", Entry.Message},
    };
    if (!Entry.Source.empty()) {
        Line["source"] = Entry.Source;
    }
    if (!Entry.SystemName.empty()) {
        Line["system"] = Entry.SystemName;
        Line["tick"] = Entry.SimTick;
    }
    return Line;
}

core::Unexpected UnknownLogLevel(std::string_view Name) {
    return core::Fail(core::ErrorCode::InvalidData, std::format("unknown log level '{}'", Name));
}

core::Result<core::Json> HandleLogRead(EditorCommandRegistry& Commands, const LogReadParams& Params) {
    const std::optional<core::LogLevel> MinLevel = core::ParseLogLevel(Params.MinLevel);
    if (!MinLevel) {
        return UnknownLogLevel(Params.MinLevel);
    }
    const core::LogHistory& History = Commands.GetRuntime().GetLogHistory();
    const core::LogHistoryReadResult Read = ReadMatchingLines(History, Params, *MinLevel);
    core::Json Lines = core::Json::MakeArray();
    for (const core::LogHistoryEntry& Entry : Read.Entries) {
        Lines.PushBack(DescribeLogLine(Entry));
    }
    return core::Json{
        {"lines", std::move(Lines)},
        {"last_sequence", Read.LastSequence},
        {"omitted", Read.OverLimitCount},
        {"dropped", Read.EvictedCount},
        {"warnings_since", History.CountOfLevelAfter(Params.AfterSequence, core::LogLevel::Warn)},
        {"errors_since",
         History.CountOfLevelAfter(Params.AfterSequence, core::LogLevel::Error) +
             History.CountOfLevelAfter(Params.AfterSequence, core::LogLevel::Fatal)},
        {"min_levels", LogMinLevelsJson()},
    };
}

core::Result<core::Json> HandleLogSetLevel(EditorCommandRegistry&, const LogSetLevelParams& Params) {
    const std::optional<core::LogLevel> Level = core::ParseLogLevel(Params.Level);
    if (!Level) {
        return UnknownLogLevel(Params.Level);
    }
    const std::optional<core::LogCategory>& OnlyCategory = Params.Category;
    if (OnlyCategory.has_value()) {
        core::Logger::SetMinLevel(*OnlyCategory, *Level);
    } else {
        core::Logger::SetMinLevel(*Level);
    }
    return core::Json{{"min_levels", LogMinLevelsJson()}};
}

core::Result<core::Json> HandleDebugDraw(EditorCommandRegistry& Commands, const DebugDrawParams& Params) {
    world::DebugDrawBuffer& Debug = Commands.GetRuntime().GetWorld().GetDebugDraw();
    const u32 DurationFrames = Params.DurationFrames.value_or(world::DebugLineCommand::UntilCleared);
    if (Params.Clear) {
        Debug.Clear();
    }
    if (const std::optional<DebugDrawLineParams>& Line = Params.Line) {
        Debug.AddLine(Line->Start, Line->End, Line->Color, Params.DepthTest, DurationFrames);
    }
    if (const std::optional<DebugDrawBoxParams>& Box = Params.Box) {
        Debug.AddWireBox(
            Box->Center,
            Box->HalfExtents,
            core::Quat{1.0f, 0.0f, 0.0f, 0.0f},
            Box->Color,
            Params.DepthTest,
            DurationFrames
        );
    }
    if (const std::optional<DebugDrawSphereParams>& Sphere = Params.Sphere) {
        Debug.AddWireSphere(Sphere->Center, Sphere->Radius, Sphere->Color, 16, Params.DepthTest, DurationFrames);
    }
    if (const std::optional<DebugDrawAxesParams>& Axes = Params.Axes) {
        Debug.AddWorldAxes(Axes->Origin, Axes->Length, Params.DepthTest, DurationFrames);
    }
    return Debug.Inspect();
}

core::Result<core::Json> HandlePerformanceSnapshot(
    EditorCommandRegistry& Commands,
    const PerformanceInspectParams& Params
) {
    return Commands.GetRuntime().CapturePerformanceSnapshot(
        runtime::PerformanceSnapshotOptions{.TopSystems = Params.TopSystems}
    );
}

core::Result<core::Json> HandlePerformanceReset(EditorCommandRegistry& Commands, const PerformanceResetParams&) {
    Commands.GetRuntime().ResetPerformancePeaks();
    return core::Json::MakeObject();
}

}  // namespace

core::Json EditorCommandRegistry::ReadNewProblems(u64 AfterSequence) {
    constexpr u32 MaxLines = 5;
    core::Result<core::Json> Read =
        HandleLogRead(*this, LogReadParams{.AfterSequence = AfterSequence, .Limit = MaxLines});
    if (!Read) {
        PLANA_LOG_WARN("New log lines cannot be told: {}", Read.error().Message);
        return {};
    }
    return *std::move(Read);
}

std::vector<EditorCommand> ListDebugCommands(const world::World&) {
    return {
        MakeCommand<EditorCommandKind::Query, &HandleLogRead>(
            "log_read",
            "Read the engine's recent log lines (newest kept: 2000). Default: warnings and errors only. Pass "
            "after_sequence = the last_sequence of your previous read to get only new lines; check this "
            "after changing the game or rebuilding, since problems often show only in the log. A line logged "
            "inside a scheduled system also has system (its name) and tick (the simulation tick). contains "
            "filters by text (message, category or system); category keeps one category (the module that "
            "logged: Render, Physics, Game ...). min_levels in the reply is each category's lowest kept level "
            "(log_set_level changes it)"
        ),
        MakeCommand<EditorCommandKind::Control, &HandleLogSetLevel>(
            "log_set_level",
            "Set the lowest log level the engine keeps, for one category (\"Physics\") or, without category, "
            "for all. Lines below it are never made, so log_read cannot show them. Every category starts at "
            "info; use debug on one category while chasing a problem, then set it back to info. "
            "Live only (the person sets start values with --log-level). log_read's min_levels shows the "
            "current levels"
        ),
        MakeCommand<EditorCommandKind::Query, &HandlePerformanceSnapshot>(
            "perf_inspect",
            "Where frame time goes; use it for 'slow', 'stutter' or 'fps'. Gives frame time average, "
            "max and p50/p95/p99 of the recent frames, the slowest recent frame broken down into "
            "stages and its slowest systems, the systems with the most total time (top_systems, "
            "default 5, 0 = all), per-stage CPU time, GPU time per render pass (the last measured "
            "frame, read without waiting for the GPU), draw counts, long frames, audio underruns, and the memory of "
            "the process and the GPU (compare two answers some minutes apart to find a leak). "
            "Start from the largest number. perf_reset starts a new measuring window"
        ),
        MakeCommand<EditorCommandKind::Control, &HandlePerformanceReset>(
            "perf_reset",
            "Clear the maxima and the recent frames that perf_inspect shows, to measure from now on"
        ),
        MakeCommand<EditorCommandKind::Control, &HandleDebugDraw>(
            "debug_draw",
            "Draw debug shapes in WorldPosition64 coordinates: give the shapes to draw (line, box, sphere, axes), "
            "each with its own fields. Returns what is drawn now"
        ),
    };
}

}  // namespace plana::agent
