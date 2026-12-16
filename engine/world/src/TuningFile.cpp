#include "plana/world/TuningFile.h"

#include <format>
#include <optional>
#include <string>
#include <utility>
#include <vector>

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
    core::Json Values = Source.TuningToJson(Name);
    if (const TuningSlot* const Slot = Source.FindTuning(Name); Slot != nullptr && Values.IsObject()) {
        std::vector<std::string> DefaultKeys;
        for (const auto& [Key, Value] : std::as_const(Values).Members()) {
            if (const core::Json* const Default = Slot->Defaults.Find(Key); Default != nullptr && *Default == Value) {
                DefaultKeys.push_back(Key);
            }
        }
        for (const std::string& Key : DefaultKeys) {
            (void)Values.Erase(Key);
        }
    }
    return core::Json{
        {"schema_version", TuningFileSchemaVersion},
        {"values", std::move(Values)},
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
    const core::Result<std::string> RawText = Vfs.ReadText(Path);
    if (!RawText) {
        return core::Fail(RawText.error().WithContext("tuning"));
    }
    const std::optional<core::Json> Parsed = core::Json::Parse(*RawText);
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
        {"values", Source.TuningToJson(Name)},
    };
}

}  // namespace plana::world
