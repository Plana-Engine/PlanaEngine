// Agent debug tools: log_read, log_set_level and debug_draw.

#include <cstddef>
#include <format>
#include <optional>
#include <string>
#include <string_view>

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

// Reads the optional "category" parameter: a LogCategory name such as "Physics". OutCategory stays empty when the
// parameter is missing.
bool ReadOptionalLogCategory(
    const core::Json& Params,
    std::optional<core::LogCategory>& OutCategory,
    std::string& OutError
) {
    std::string Name;
    if (!ReadOptionalString(Params, "category", {}, Name, OutError)) {
        return false;
    }
    OutCategory.reset();
    if (Name.empty()) {
        return true;
    }
    OutCategory = core::EnumFromName<core::LogCategory>(Name);
    if (!OutCategory.has_value()) {
        OutError = std::format("unknown category '{}'", Name);
        return false;
    }
    return true;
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

bool AgentDispatcher::HandleLogRead(const core::Json& Params, core::Json& OutResult, std::string& OutError) {
    u64 AfterSequence = 0;
    u32 Limit = 50;
    std::string LevelName;
    std::string Contains;
    std::optional<core::LogCategory> OnlyCategory;
    if (!ReadOptionalU64(Params, "after_sequence", 0u, AfterSequence, OutError) ||
        !ReadOptionalU32(Params, "limit", 50u, Limit, OutError) ||
        !ReadOptionalString(Params, "min_level", "warn", LevelName, OutError) ||
        !ReadOptionalString(Params, "contains", {}, Contains, OutError) ||
        !ReadOptionalLogCategory(Params, OnlyCategory, OutError)) {
        return false;
    }
    core::LogLevel MinLevel = core::LogLevel::Warn;
    if (!core::TryParseLogLevel(LevelName, MinLevel)) {
        OutError = std::format("unknown min_level '{}' (debug, info, warn, error, fatal)", LevelName);
        return false;
    }
    if (Limit < 1u || Limit > 500u) {
        OutError = std::format("'limit' must be 1-500, got {}", Limit);
        return false;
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
    OutResult = core::Json{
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
    return true;
}

bool AgentDispatcher::HandleLogSetLevel(const core::Json& Params, core::Json& OutResult, std::string& OutError) {
    std::string LevelName;
    std::optional<core::LogCategory> OnlyCategory;
    if (!ReadOptionalString(Params, "level", {}, LevelName, OutError) ||
        !ReadOptionalLogCategory(Params, OnlyCategory, OutError)) {
        return false;
    }
    core::LogLevel Level = core::LogLevel::Info;
    if (!core::TryParseLogLevel(LevelName, Level)) {
        OutError = std::format("log_set_level needs level (debug, info, warn, error, fatal), got '{}'", LevelName);
        return false;
    }
    if (OnlyCategory.has_value()) {
        core::Logger::SetMinLevel(*OnlyCategory, Level);
    } else {
        core::Logger::SetMinLevel(Level);
    }
    OutResult = core::Json{{"min_levels", LogMinLevelsJson()}};
    return true;
}

bool AgentDispatcher::HandleDebugDraw(const core::Json& Params, core::Json& OutResult, std::string& OutError) {
    std::string Kind;
    u32 Duration = 1u;
    bool DepthTest = true;
    if (!ReadOptionalString(Params, "kind", "line", Kind, OutError) ||
        !ReadOptionalU32(Params, "duration_frames", 1u, Duration, OutError) ||
        !ReadOptionalBool(Params, "depth_test", true, DepthTest, OutError)) {
        return false;
    }

    core::Vec4 Color{0.25f, 0.95f, 0.40f, 1.0f};
    if (Params.Contains("color")) {
        std::string Error;
        if (!core::FieldCodec<core::Vec4>::FromJson(Params["color"], Color, Error)) {
            OutError = std::format("color: {}", Error);
            return false;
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
            OutError = "line requires valid 'start' and 'end' WorldPosition64 [x, y, z] arrays";
            return false;
        }
        Debug.AddLine(Start, End, Color, DepthTest, Duration);
    } else if (Kind == "box") {
        core::WorldPosition64 Center{};
        core::Vec3 HalfExtents{0.5f, 0.5f, 0.5f};
        std::string Error;
        if (Params.Contains("center") &&
            !core::FieldCodec<core::WorldPosition64>::FromJson(Params["center"], Center, Error)) {
            OutError = std::format("center: {}", Error);
            return false;
        }
        if (Params.Contains("half_extents") &&
            !core::FieldCodec<core::Vec3>::FromJson(Params["half_extents"], HalfExtents, Error)) {
            OutError = std::format("half_extents: {}", Error);
            return false;
        }
        Debug.AddWireBox(Center, HalfExtents, core::Quat{1.0f, 0.0f, 0.0f, 0.0f}, Color, DepthTest, Duration);
    } else if (Kind == "sphere") {
        core::WorldPosition64 Center{};
        std::string Error;
        if (Params.Contains("center") &&
            !core::FieldCodec<core::WorldPosition64>::FromJson(Params["center"], Center, Error)) {
            OutError = std::format("center: {}", Error);
            return false;
        }
        f32 Radius = 0.5f;
        if (!ReadOptionalF32(Params, "radius", 0.5f, Radius, OutError)) {
            return false;
        }
        Debug.AddWireSphere(Center, Radius, Color, 16, DepthTest, Duration);
    } else if (Kind == "axes") {
        core::WorldPosition64 Origin{};
        std::string Error;
        if (Params.Contains("origin") &&
            !core::FieldCodec<core::WorldPosition64>::FromJson(Params["origin"], Origin, Error)) {
            OutError = std::format("origin: {}", Error);
            return false;
        }
        f32 Length = 1.5f;
        if (!ReadOptionalF32(Params, "length", 1.5f, Length, OutError)) {
            return false;
        }
        Debug.AddWorldAxes(Origin, Length, DepthTest, Duration);
    } else {
        OutError = std::format("unknown debug_draw kind '{}'", Kind);
        return false;
    }

    OutResult = Debug.Inspect();
    return true;
}

}  // namespace plana::agent
