// Agent debug tools: log_read, log_set_level and debug_draw.

#include <cstddef>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "AgentToolParams.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/core/AsciiText.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Log.h"
#include "plana/core/LogHistory.h"
#include "plana/core/Types.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/World.h"

namespace plana::agent {

namespace {

// Reads the optional "category" parameter: a LogCategory name such as "Physics"; empty when the parameter is missing.
std::optional<core::LogCategory> ReadOptionalLogCategory(AgentParamsReader& Reader) {
    const std::string Name = Reader.ReadString("category");
    if (Name.empty()) {
        return std::nullopt;
    }
    const std::optional<core::LogCategory> Category = core::EnumFromName<core::LogCategory>(Name);
    if (!Category.has_value()) {
        Reader.Fail(std::format("unknown category '{}'", Name));
    }
    return Category;
}

// {"Core": "info", ...}: each category's current minimum level.
core::Json LogMinLevelsJson() {
    core::Json MinLevels = core::Json::MakeObject();
    for (const core::LogCategory Category : core::EnumValues<core::LogCategory>) {
        MinLevels[std::string(core::Logger::CategoryToString(Category))] =
            core::ToLowerAscii(core::Logger::LevelToString(core::Logger::GetMinLevel(Category)));
    }
    return MinLevels;
}

}  // namespace

core::Result<core::Json> AgentDispatcher::HandleLogRead(const core::Json& Params) {
    AgentParamsReader Reader(Params);
    const u64 AfterSequence = Reader.ReadU64("after_sequence", 0u);
    const u32 Limit = Reader.ReadU32("limit", 50u);
    const std::string LevelName = Reader.ReadString("min_level", "warn");
    const std::string Contains = Reader.ReadString("contains");
    const std::optional<core::LogCategory> OnlyCategory = ReadOptionalLogCategory(Reader);
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    core::LogLevel MinLevel = core::LogLevel::Warn;
    if (!core::TryParseLogLevel(LevelName, MinLevel)) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("unknown min_level '{}' (debug, info, warn, error, fatal)", LevelName)
        );
    }
    if (Limit < 1u || Limit > 500u) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("'limit' must be 1-500, got {}", Limit));
    }

    const core::LogHistory& History = TargetRuntime.GetLogHistory();
    // Read everything after the cursor first, so `contains` filters before the limit keeps the newest matches.
    const bool Filtered = !Contains.empty() || OnlyCategory.has_value();
    core::LogHistoryReadResult Read = History.Read(AfterSequence, MinLevel, Filtered ? 100000u : Limit);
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
        {"warnings_since", History.CountAfter(AfterSequence, core::LogLevel::Warn)},
        {"errors_since",
         History.CountAfter(AfterSequence, core::LogLevel::Error) +
             History.CountAfter(AfterSequence, core::LogLevel::Fatal)},
        {"min_levels", LogMinLevelsJson()},
    };
}

core::Result<core::Json> AgentDispatcher::HandleLogSetLevel(const core::Json& Params) {
    AgentParamsReader Reader(Params);
    const std::string LevelName = Reader.ReadString("level");
    const std::optional<core::LogCategory> OnlyCategory = ReadOptionalLogCategory(Reader);
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    core::LogLevel Level = core::LogLevel::Info;
    if (!core::TryParseLogLevel(LevelName, Level)) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("log_set_level needs level (debug, info, warn, error, fatal), got '{}'", LevelName)
        );
    }
    if (OnlyCategory.has_value()) {
        core::Logger::SetMinLevel(*OnlyCategory, Level);
    } else {
        core::Logger::SetMinLevel(Level);
    }
    return core::Json{{"min_levels", LogMinLevelsJson()}};
}

core::Result<core::Json> AgentDispatcher::HandleDebugDraw(const core::Json& Params) {
    AgentParamsReader Reader(Params);
    const std::string Kind = Reader.ReadString("kind", "line");
    const u32 Duration = Reader.ReadU32("duration_frames", 1u);
    const bool DepthTest = Reader.ReadBool("depth_test", true);
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }

    core::Vec4 Color{0.25f, 0.95f, 0.40f, 1.0f};
    if (Params.Contains("color")) {
        std::string Error;
        if (!core::FieldCodec<core::Vec4>::FromJson(Params["color"], Color, Error)) {
            return core::Fail(core::ErrorCode::InvalidData, std::format("color: {}", Error));
        }
    }

    world::DebugDrawBuffer& Debug = TargetRuntime.GetWorld().GetDebugDraw();
    if (Kind == "clear") {
        Debug.Clear();
    } else if (Kind == "line") {
        core::WorldPosition64 Start{};
        core::WorldPosition64 End{};
        std::string Error;
        if (!Params.Contains("start") || !Params.Contains("end") ||
            !core::FieldCodec<core::WorldPosition64>::FromJson(Params["start"], Start, Error) ||
            !core::FieldCodec<core::WorldPosition64>::FromJson(Params["end"], End, Error)) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                "line requires valid 'start' and 'end' WorldPosition64 [x, y, z] arrays"
            );
        }
        Debug.AddLine(Start, End, Color, DepthTest, Duration);
    } else if (Kind == "box") {
        core::WorldPosition64 Center{};
        core::Vec3 HalfExtents{0.5f, 0.5f, 0.5f};
        std::string Error;
        if (Params.Contains("center") &&
            !core::FieldCodec<core::WorldPosition64>::FromJson(Params["center"], Center, Error)) {
            return core::Fail(core::ErrorCode::InvalidData, std::format("center: {}", Error));
        }
        if (Params.Contains("half_extents") &&
            !core::FieldCodec<core::Vec3>::FromJson(Params["half_extents"], HalfExtents, Error)) {
            return core::Fail(core::ErrorCode::InvalidData, std::format("half_extents: {}", Error));
        }
        Debug.AddWireBox(Center, HalfExtents, core::Quat{1.0f, 0.0f, 0.0f, 0.0f}, Color, DepthTest, Duration);
    } else if (Kind == "sphere") {
        core::WorldPosition64 Center{};
        std::string Error;
        if (Params.Contains("center") &&
            !core::FieldCodec<core::WorldPosition64>::FromJson(Params["center"], Center, Error)) {
            return core::Fail(core::ErrorCode::InvalidData, std::format("center: {}", Error));
        }
        const f32 Radius = Reader.ReadF32("radius", 0.5f);
        if (core::Result<void> Read = Reader.Finish(); !Read) {
            return core::Fail(std::move(Read).error());
        }
        Debug.AddWireSphere(Center, Radius, Color, 16, DepthTest, Duration);
    } else if (Kind == "axes") {
        core::WorldPosition64 Origin{};
        std::string Error;
        if (Params.Contains("origin") &&
            !core::FieldCodec<core::WorldPosition64>::FromJson(Params["origin"], Origin, Error)) {
            return core::Fail(core::ErrorCode::InvalidData, std::format("origin: {}", Error));
        }
        const f32 Length = Reader.ReadF32("length", 1.5f);
        if (core::Result<void> Read = Reader.Finish(); !Read) {
            return core::Fail(std::move(Read).error());
        }
        Debug.AddWorldAxes(Origin, Length, DepthTest, Duration);
    } else {
        return core::Fail(core::ErrorCode::InvalidData, std::format("unknown debug_draw kind '{}'", Kind));
    }

    return Debug.Inspect();
}

}  // namespace plana::agent
