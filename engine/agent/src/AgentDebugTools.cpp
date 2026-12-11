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
    // The tool schema holds category to the LogCategory names.
    return core::EnumFromName<core::LogCategory>(Name);
}

// Params[Key] as a position, origin when missing; the tool schema already checked its shape.
core::WorldPosition64 ReadSchemaCheckedPosition(const core::Json& Params, std::string_view Key) {
    if (!Params.Contains(Key)) {
        return core::WorldPosition64{};
    }
    return core::FieldCodec<core::WorldPosition64>::FromJson(Params[Key]).value_or(core::WorldPosition64{});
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
    // The tool schema holds min_level to the level names and limit to 1..500.
    core::LogLevel MinLevel = core::LogLevel::Warn;
    (void)core::TryParseLogLevel(LevelName, MinLevel);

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
    // The tool schema requires level and holds it to the level names.
    core::LogLevel Level = core::LogLevel::Info;
    (void)core::TryParseLogLevel(LevelName, Level);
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
        core::Result<core::Vec4> Parsed = core::FieldCodec<core::Vec4>::FromJson(Params["color"]);
        if (!Parsed) {
            return core::Fail(std::move(Parsed).error().WithContext("color"));
        }
        Color = *Parsed;
    }

    world::DebugDrawBuffer& Debug = TargetRuntime.GetWorld().GetDebugDraw();
    if (Kind == "clear") {
        Debug.Clear();
    } else if (Kind == "line") {
        const core::Result<core::WorldPosition64> Start = core::FieldCodec<core::WorldPosition64>::FromJson(
            Params.Contains("start") ? Params["start"] : core::Json()
        );
        const core::Result<core::WorldPosition64> End =
            core::FieldCodec<core::WorldPosition64>::FromJson(Params.Contains("end") ? Params["end"] : core::Json());
        if (!Start || !End) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                "line requires valid 'start' and 'end' WorldPosition64 [x, y, z] arrays"
            );
        }
        Debug.AddLine(*Start, *End, Color, DepthTest, Duration);
    } else if (Kind == "box") {
        const core::WorldPosition64 Center = ReadSchemaCheckedPosition(Params, "center");
        const core::Vec3 DefaultHalfExtents{0.5f, 0.5f, 0.5f};
        const core::Vec3 HalfExtents = Params.Contains("half_extents")
            ? core::FieldCodec<core::Vec3>::FromJson(Params["half_extents"]).value_or(DefaultHalfExtents)
            : DefaultHalfExtents;
        Debug.AddWireBox(Center, HalfExtents, core::Quat{1.0f, 0.0f, 0.0f, 0.0f}, Color, DepthTest, Duration);
    } else if (Kind == "sphere") {
        const core::WorldPosition64 Center = ReadSchemaCheckedPosition(Params, "center");
        const f32 Radius = Reader.ReadF32("radius", 0.5f);
        if (core::Result<void> Read = Reader.Finish(); !Read) {
            return core::Fail(std::move(Read).error());
        }
        Debug.AddWireSphere(Center, Radius, Color, 16, DepthTest, Duration);
    } else {  // "axes": the tool schema holds kind to the five names.
        const core::WorldPosition64 Origin = ReadSchemaCheckedPosition(Params, "origin");
        const f32 Length = Reader.ReadF32("length", 1.5f);
        if (core::Result<void> Read = Reader.Finish(); !Read) {
            return core::Fail(std::move(Read).error());
        }
        Debug.AddWorldAxes(Origin, Length, DepthTest, Duration);
    }

    return Debug.Inspect();
}

}  // namespace plana::agent
