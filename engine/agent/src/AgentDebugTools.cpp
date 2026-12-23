#include <cstddef>
#include <format>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "AgentToolParams.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/core/AsciiText.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Log.h"
#include "plana/core/LogHistory.h"
#include "plana/core/Types.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/World.h"

namespace plana::agent {

constexpr std::initializer_list<std::string_view> LogLevelNames{"debug", "info", "warn", "error", "fatal"};

const core::TypeDescriptor& LogReadParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<LogReadParams>()
                                                       .Field("AfterSequence", &LogReadParams::AfterSequence)
                                                       .Field("Limit", &LogReadParams::Limit)
                                                       .Range(1.0, 500.0)
                                                       .Field("MinLevel", &LogReadParams::MinLevel)
                                                       .OneOf(LogLevelNames)
                                                       .Field("Contains", &LogReadParams::Contains)
                                                       .Field("Category", &LogReadParams::Category)
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& LogSetLevelParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<LogSetLevelParams>()
                                                       .Field("Level", &LogSetLevelParams::Level)
                                                       .Required()
                                                       .OneOf(LogLevelNames)
                                                       .Field("Category", &LogSetLevelParams::Category)
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& DebugDrawLineParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<DebugDrawLineParams>()
                                                       .Field("Start", &DebugDrawLineParams::Start)
                                                       .Required()
                                                       .Field("End", &DebugDrawLineParams::End)
                                                       .Required()
                                                       .Field("Color", &DebugDrawLineParams::Color)
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& DebugDrawBoxParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<DebugDrawBoxParams>()
                                                       .Field("Center", &DebugDrawBoxParams::Center)
                                                       .Field("HalfExtents", &DebugDrawBoxParams::HalfExtents)
                                                       .Field("Color", &DebugDrawBoxParams::Color)
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& DebugDrawSphereParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<DebugDrawSphereParams>()
                                                       .Field("Center", &DebugDrawSphereParams::Center)
                                                       .Field("Radius", &DebugDrawSphereParams::Radius)
                                                       .Field("Color", &DebugDrawSphereParams::Color)
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& DebugDrawAxesParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<DebugDrawAxesParams>()
                                                       .Field("Origin", &DebugDrawAxesParams::Origin)
                                                       .Field("Length", &DebugDrawAxesParams::Length)
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& DebugDrawParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<DebugDrawParams>()
                                                       .Field("Clear", &DebugDrawParams::Clear)
                                                       .Describe("true removes the shapes drawn before")
                                                       .Field("Line", &DebugDrawParams::Line)
                                                       .Field("Box", &DebugDrawParams::Box)
                                                       .Field("Sphere", &DebugDrawParams::Sphere)
                                                       .Field("Axes", &DebugDrawParams::Axes)
                                                       .Field("DepthTest", &DebugDrawParams::DepthTest)
                                                       .Field("DurationFrames", &DebugDrawParams::DurationFrames)
                                                       .Build();
    return Descriptor;
}

namespace {

core::Json LogMinLevelsJson() {
    core::Json MinLevels = core::Json::MakeObject();
    for (const core::LogCategory Category : core::EnumValues<core::LogCategory>) {
        MinLevels[std::string(core::Logger::CategoryToString(Category))] =
            core::ToLowerAscii(core::Logger::LevelToString(core::Logger::GetMinLevel(Category)));
    }
    return MinLevels;
}

core::Unexpected UnknownLogLevel(std::string_view Name) {
    return core::Fail(core::ErrorCode::InvalidData, std::format("unknown log level '{}'", Name));
}

}  // namespace

core::Result<core::Json> EditorCommandRegistry::HandleLogRead(const LogReadParams& Params) {
    const u64 AfterSequence = Params.AfterSequence;
    const u32 Limit = Params.Limit;
    const std::string& Contains = Params.Contains;
    const std::optional<core::LogCategory>& OnlyCategory = Params.Category;
    const std::optional<core::LogLevel> MinLevel = core::ParseLogLevel(Params.MinLevel);
    if (!MinLevel) {
        return UnknownLogLevel(Params.MinLevel);
    }

    const core::LogHistory& History = TargetRuntime.GetLogHistory();
    const bool Filtered = !Contains.empty() || OnlyCategory.has_value();
    core::LogHistoryReadResult Read = History.Read(AfterSequence, *MinLevel, Filtered ? 100000u : Limit);
    if (Filtered) {
        std::erase_if(Read.Entries, [&Contains, &OnlyCategory](const core::LogHistoryEntry& Entry) {
            if (OnlyCategory.has_value() && Entry.Category != *OnlyCategory) {
                return true;
            }
            return !Contains.empty() && Entry.Message.find(Contains) == std::string::npos &&
                core::Logger::CategoryToString(Entry.Category).find(Contains) == std::string_view::npos &&
                Entry.SystemName.find(Contains) == std::string::npos;
        });
        if (Read.Entries.size() > Limit) {
            Read.OmittedCount = Read.Entries.size() - Limit;
            Read.Entries.erase(Read.Entries.begin(), Read.Entries.end() - static_cast<std::ptrdiff_t>(Limit));
        } else {
            Read.OmittedCount = 0;
        }
    }

    core::Json Lines = core::Json::MakeArray();
    for (const core::LogHistoryEntry& Entry : Read.Entries) {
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
        Lines.PushBack(std::move(Line));
    }
    return core::Json{
        {"lines", std::move(Lines)},
        {"last_sequence", Read.LastSequence},
        {"omitted", Read.OmittedCount},
        {"dropped", Read.DroppedCount},
        {"warnings_since", History.CountOfLevelAfter(AfterSequence, core::LogLevel::Warn)},
        {"errors_since",
         History.CountOfLevelAfter(AfterSequence, core::LogLevel::Error) +
             History.CountOfLevelAfter(AfterSequence, core::LogLevel::Fatal)},
        {"min_levels", LogMinLevelsJson()},
    };
}

core::Json EditorCommandRegistry::ReadNewProblems(u64 AfterSequence) {
    constexpr u32 MaxLines = 5;
    core::Result<core::Json> Read = HandleLogRead(LogReadParams{.AfterSequence = AfterSequence, .Limit = MaxLines});
    return Read ? *std::move(Read) : core::Json{};
}

core::Result<core::Json> EditorCommandRegistry::HandleLogSetLevel(const LogSetLevelParams& Params) {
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

core::Result<core::Json> EditorCommandRegistry::HandleDebugDraw(const DebugDrawParams& Params) {
    world::DebugDrawBuffer& Debug = TargetRuntime.GetWorld().GetDebugDraw();
    if (Params.Clear) {
        Debug.Clear();
    }
    if (const std::optional<DebugDrawLineParams>& Line = Params.Line) {
        Debug.AddLine(Line->Start, Line->End, Line->Color, Params.DepthTest, Params.DurationFrames);
    }
    if (const std::optional<DebugDrawBoxParams>& Box = Params.Box) {
        Debug.AddWireBox(
            Box->Center,
            Box->HalfExtents,
            core::Quat{1.0f, 0.0f, 0.0f, 0.0f},
            Box->Color,
            Params.DepthTest,
            Params.DurationFrames
        );
    }
    if (const std::optional<DebugDrawSphereParams>& Sphere = Params.Sphere) {
        Debug.AddWireSphere(Sphere->Center, Sphere->Radius, Sphere->Color, 16, Params.DepthTest, Params.DurationFrames);
    }
    if (const std::optional<DebugDrawAxesParams>& Axes = Params.Axes) {
        Debug.AddWorldAxes(Axes->Origin, Axes->Length, Params.DepthTest, Params.DurationFrames);
    }
    return Debug.Inspect();
}

}  // namespace plana::agent
