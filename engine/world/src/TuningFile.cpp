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

core::Json TuningFileJson(const World& Source, std::string_view Name) {
    core::Json Values = Source.TuningToJson(Name, core::FieldFilter::Saved);
    if (const TuningSlot* const Slot = Source.FindTuning(Name); Slot != nullptr && Values.IsObject()) {
        std::vector<std::string> DefaultKeys;
        for (const auto& [Key, Value] : std::as_const(Values).Members()) {
            if (const core::Json* const Default = Slot->Defaults.Find(Key); Default != nullptr && *Default == Value) {
                DefaultKeys.push_back(Key);
            }
        }
        for (const std::string& Key : DefaultKeys) {
            Values.Erase(Key);
        }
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
    return Values ? Slot.Check(*Values) : core::Fail(Values.error());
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
    if (!Parsed) {
        return core::Fail(Parsed.error().WithContext("tuning"));
    }
    if (core::Result<void> Replaced = ReplaceTuningFromFileJson(Target, Name, *Parsed); !Replaced) {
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
    if (core::Result<void> Written = Vfs.WriteTextAtomic(Path, core::ToCanonicalJsonText(TuningFileJson(Source, Name)));
        !Written) {
        return Written;
    }
    Source.NoteTuningIsAsInFile(Name);
    return {};
}

core::Json FindUnsavedTuningFields(const World& Source, const TuningSlot& Slot) {
    core::Json Unsaved = core::Json::MakeObject();
    const core::Json Live = Source.TuningToJson(Slot.Name, core::FieldFilter::Saved);
    for (const auto& [Key, Value] : Live.Members()) {
        const core::FieldDescriptor* const Field = Slot.Descriptor->FindField(Key);
        if (Field != nullptr && core::HasFieldFlag(Field->Flags, core::FieldFlags::ViewOption)) {
            continue;
        }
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
