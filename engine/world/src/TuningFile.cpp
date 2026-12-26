#include "plana/world/TuningFile.h"

#include <array>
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

constexpr std::array<core::SchemaUpgradeStep, 0> TuningFileUpgradeSteps{};

}  // namespace

std::span<const core::SchemaUpgradeStep> GetTuningFileUpgradeSteps() noexcept {
    return TuningFileUpgradeSteps;
}

i32 GetTuningFileSchemaVersion() noexcept {
    return core::CurrentSchemaVersion(TuningFileUpgradeSteps);
}

std::string TuningFilePath(const TuningSlot& Slot) {
    return std::format("{}://tuning/{}.json", Slot.GameOwned ? "game" : "engine", Slot.Name);
}

std::string OldTuningFilePath(const TuningSlot& Slot) {
    return std::format("{}://config/{}.json", Slot.GameOwned ? "game" : "engine", Slot.Name);
}

const TuningSlot* FindTuningByFilePath(const World& Source, std::string_view LogicalPath) {
    for (const TuningSlot& Slot : Source.GetTunings()) {
        if (TuningFilePath(Slot) == LogicalPath) {
            return &Slot;
        }
    }
    return nullptr;
}

namespace {

[[nodiscard]] std::vector<std::string> ListKeysWithDefaultValue(const TuningSlot& Slot, const core::Json& Values) {
    std::vector<std::string> Keys;
    for (const auto& [Key, Value] : Values.Members()) {
        if (const core::Json* const Default = Slot.Defaults.Find(Key); Default != nullptr && *Default == Value) {
            Keys.push_back(Key);
        }
    }
    return Keys;
}

// Drops the entries of a map field ("contexts") that are as in the defaults: reading the file adds to those.
void EraseDefaultEntries(const TuningSlot& Slot, core::Json& Values) {
    for (const core::FieldDescriptor& Field : Slot.Descriptor->Fields) {
        core::Json* const Entries = Field.MergeJson != nullptr ? Values.Find(Field.JsonKey) : nullptr;
        const core::Json* const Default = Entries != nullptr ? Slot.Defaults.Find(Field.JsonKey) : nullptr;
        if (Default == nullptr) {
            continue;
        }
        for (const auto& [Name, Entry] : Default->Members()) {
            if (const core::Json* const Now = std::as_const(*Entries).Find(Name); Now != nullptr && *Now == Entry) {
                Entries->Erase(Name);
            }
        }
    }
}

}  // namespace

core::Json TuningFileJson(const World& Source, std::string_view Name) {
    core::Json Values = Source.TuningToJson(Name, core::FieldFilter::InFile);
    if (const TuningSlot* const Slot = Source.FindTuning(Name); Slot != nullptr && Values.IsObject()) {
        for (const std::string& Key : ListKeysWithDefaultValue(*Slot, Values)) {
            Values.Erase(Key);
        }
        EraseDefaultEntries(*Slot, Values);
    }
    return core::Json{
        {"schema_version", GetTuningFileSchemaVersion()},
        {"values", std::move(Values)},
    };
}

namespace {

[[nodiscard]] core::Result<core::Json> ReadTuningValues(
    std::string_view Name,
    core::Json FileJson,
    std::span<const core::SchemaUpgradeStep> UpgradeSteps
) {
    if (core::Result<void> Upgraded = core::UpgradeSchemaVersion(FileJson, UpgradeSteps); !Upgraded) {
        return core::Fail(std::move(Upgraded).error().WithContext(std::format("{} tuning", Name)));
    }
    core::JsonObjectReader Reader(FileJson, std::format("{} tuning", Name));
    i32 SchemaVersion = 0;
    Reader.Read("schema_version", SchemaVersion);
    const core::Json* Values = Reader.Find("values");
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    return Values != nullptr ? *Values : core::Json::MakeObject();
}

}  // namespace

core::Result<void> CheckTuningFileJson(const TuningSlot& Slot, core::Json FileJson) {
    const core::Result<core::Json> Values =
        ReadTuningValues(Slot.Name, std::move(FileJson), GetTuningFileUpgradeSteps());
    if (!Values) {
        return core::Fail(Values.error());
    }
    if (core::Result<void> Checked = Slot.Check(*Values); !Checked) {
        return Checked;
    }
    if (const std::vector<std::string> Repeated = ListKeysWithDefaultValue(Slot, *Values); !Repeated.empty()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("'{}' repeats its default; a tuning file holds only changed values", Repeated.front())
        );
    }
    return {};
}

core::Result<void> ReplaceTuningFromFileJson(
    World& Target,
    std::string_view Name,
    core::Json FileJson,
    std::span<const core::SchemaUpgradeStep> UpgradeSteps
) {
    const core::Result<core::Json> Values = ReadTuningValues(Name, std::move(FileJson), UpgradeSteps);
    if (!Values) {
        return core::Fail(Values.error());
    }
    if (core::Result<void> Written = Target.ReplaceTuning(Name, *Values); !Written) {
        return core::Fail(std::move(Written).error().WithContext(std::format("{} tuning 'values'", Name)));
    }
    return {};
}

core::Result<void> ReplaceTuningFromFileJson(World& Target, std::string_view Name, core::Json FileJson) {
    return ReplaceTuningFromFileJson(Target, Name, std::move(FileJson), GetTuningFileUpgradeSteps());
}

core::Result<void> LoadTuningFile(
    World& Target,
    std::string_view Name,
    const platform::VirtualFileSystem& Vfs,
    std::string_view Path
) {
    const core::Result<core::Json> Parsed = Vfs.ReadJson(Path);
    core::Result<void> Replaced =
        Parsed ? ReplaceTuningFromFileJson(Target, Name, *Parsed) : core::Fail(Parsed.error().WithContext("tuning"));
    if (!Replaced) {
        Target.NoteTuningFileError(Name, Replaced.error().Message);
        return Replaced;
    }
    Target.NoteTuningIsAsInFile(Name);
    return {};
}

core::Result<void> SaveTuningFile(
    World& Source,
    std::string_view Name,
    platform::VirtualFileSystem& Vfs,
    std::string_view Path
) {
    if (const TuningSlot* const Slot = Source.FindTuning(Name);
        Slot != nullptr && !Slot->FileError.empty() && TuningFilePath(*Slot) == Path && Vfs.Exists(Path)) {
        return core::Fail(
            core::ErrorCode::Refused,
            std::format(
                "nothing was written, because '{}' could not be read and a save would lose what it holds; repair or "
                "delete it: {}",
                Path,
                Slot->FileError
            )
        );
    }
    if (core::Result<void> Written = Vfs.WriteTextAtomic(Path, core::ToCanonicalJsonText(TuningFileJson(Source, Name)));
        !Written) {
        return Written;
    }
    Source.NoteTuningIsAsInFile(Name);
    return {};
}

core::Json FindUnsavedTuningFields(const World& Source, const TuningSlot& Slot) {
    core::Json Unsaved = core::Json::MakeObject();
    const core::Json Live = Source.TuningToJson(Slot.Name, core::FieldFilter::InFile);
    for (const auto& [Key, Value] : Live.Members()) {
        if (const core::Json* const InFile = Slot.Saved.Find(Key); InFile == nullptr || *InFile != Value) {
            Unsaved[Key] = Value;
        }
    }
    return Unsaved;
}

core::Json InspectTuning(const World& Source, std::string_view Name) {
    const TuningSlot* const Found = Source.FindTuning(Name);
    return core::Json{
        {"revision", Found != nullptr ? Found->Revision : 0u},
        {"values", Source.TuningToJson(Name, core::FieldFilter::Saved)},
    };
}

}  // namespace plana::world
