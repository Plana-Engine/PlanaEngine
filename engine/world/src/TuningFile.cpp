#include "plana/world/TuningFile.h"

#include <format>
#include <optional>
#include <string>

#include "plana/core/CanonicalJson.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/World.h"

namespace plana::world {

namespace {

constexpr i64 TuningFileSchemaVersion = 1;

}  // namespace

std::string TuningConfigPath(const TuningSlot& Slot) {
    return std::format("{}://config/{}.json", Slot.GameOwned ? "game" : "engine", Slot.Name);
}

const TuningSlot* FindTuningByConfigPath(const World& Source, std::string_view LogicalPath) {
    for (const TuningSlot& Slot : Source.GetTunings()) {
        if (TuningConfigPath(Slot) == LogicalPath) {
            return &Slot;
        }
    }
    return nullptr;
}

core::Json TuningFileJson(const World& Source, std::string_view Name) {
    return core::Json{
        {"schema_version", TuningFileSchemaVersion},
        {"values", Source.TuningToJson(Name)},
    };
}

core::Result<void> ReplaceTuningFromFileJson(World& Target, std::string_view Name, const core::Json& FileJson) {
    core::JsonObjectReader Reader(FileJson, std::format("{} tuning", Name));
    i64 SchemaVersion = TuningFileSchemaVersion;
    Reader.Read("schema_version", SchemaVersion);
    if (SchemaVersion != TuningFileSchemaVersion) {
        Reader.Fail("schema_version", std::format("must be {}", TuningFileSchemaVersion));
    }
    const core::Json* Values = Reader.Find("values");
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    if (core::Result<void> Written = Target.ReplaceTuning(Name, Values != nullptr ? *Values : core::Json::MakeObject());
        !Written) {
        return core::Fail(std::move(Written).error().WithContext(std::format("{} tuning 'values'", Name)));
    }
    return {};
}

core::Result<void> LoadTuningFile(
    World& Target,
    std::string_view Name,
    const platform::VirtualFileSystem& Vfs,
    std::string_view Path
) {
    std::string RawText;
    if (!Vfs.ReadText(Path, RawText)) {
        return core::Fail(core::ErrorCode::NotFound, std::format("tuning file not found: '{}'", Path));
    }
    const std::optional<core::Json> Parsed = core::Json::Parse(RawText);
    if (!Parsed.has_value()) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("invalid JSON in tuning file '{}'", Path));
    }
    return ReplaceTuningFromFileJson(Target, Name, *Parsed);
}

core::Result<void> SaveTuningFile(
    const World& Source,
    std::string_view Name,
    platform::VirtualFileSystem& Vfs,
    std::string_view Path
) {
    return Vfs.WriteTextAtomic(Path, core::ToCanonicalJsonText(TuningFileJson(Source, Name)));
}

core::Json InspectTuning(const World& Source, std::string_view Name) {
    const TuningSlot* const Found = Source.FindTuning(Name);
    return core::Json{
        {"revision", Found != nullptr ? Found->Revision : 0u},
        {"config", TuningFileJson(Source, Name)},
    };
}

core::Json InspectTunings(const World& Source) {
    core::Json Result = core::Json::MakeObject();
    for (const TuningSlot& Slot : Source.GetTunings()) {
        Result[std::string(Slot.Name)] = InspectTuning(Source, Slot.Name);
    }
    return Result;
}

}  // namespace plana::world
